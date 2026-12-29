#include "eawr/core/gc_profile.hpp"
#include "ai_engine_internal.hpp"
#include "galactic_ai_goals.hpp"
#include "galactic_ai_actions.hpp"
#include "eawr/script/numeric/backend.hpp"
#include "eawr/script/numeric/decimal.hpp"

#include <algorithm>
#include <limits>

namespace eawr::script::foc::ai {
std::optional<std::uint64_t> Engine::active_goal_count(tactical::PlayerId id, std::uint64_t category) const {
    const auto* selected = player_ai(id);
    if (!selected) return {};
    std::uint64_t count{};
    for (const auto& goal : selected->active) {
        const auto& name = selected->functions[goal.function].goal->category;
        const auto found = data_.goal_categories.find(name);
        if (found != data_.goal_categories.end() && found->second == category) ++count;
    }
    return count;
}
namespace {
template<class T> core::Result<T> refuse(std::string message) {
    return core::Result<T>::failure(detail::make_error(authoritative::codes::invalid_request, std::move(message)));
}
const Goal* goal_in(const PlayerAi& player, std::uint64_t id) {
    for (const auto* goals : {&player.active, &player.proposed})
        for (const auto& goal : *goals) if (goal.id == id) return &goal;
    return nullptr;
}
GalacticGoalIdentity identity(const PlayerAi& player, const Goal& goal, const Engine& engine) {
    GalacticGoalIdentity row;
    row.player = player.player; row.goal = goal.id; row.target = goal.target;
    row.running_plan = goal.plan;
    if (goal.potential) {
        row.potential_plan = goal.potential->id;
        row.definition = engine.plans().at(goal.potential->plan).name;
    }
    if (const auto* plan = engine.plan(goal.plan)) { row.instance = plan->instance; row.definition = engine.plans().at(plan->definition).name; }
    return row;
}
}

core::Result<std::optional<GalacticGoalIdentity>> Engine::allocate_galactic_goal(
    tactical::PlayerId id, std::size_t function_index, std::uint64_t target_id) {
    gc_profile::Scope profile_scope(gc_profile::Phase::goal_allocate);
    const auto native_record_write = native_record_scope();
    native_records_changed(id, {1});
    mark_native_state_changed();
    using Answer = std::optional<GalacticGoalIdentity>;
    // #8542: the parts of one allocation, one scope at a time (each emplace ends the previous part). Diagnostics only.
    std::optional<gc_profile::Scope> part;
    part.emplace(gc_profile::Phase::goal_alloc_validate);
    auto* player = player_ai(id);
    if (!initialized_ || !player || !player->galactic || function_index >= player->functions.size()
        || !host_->ai_world || host_->ai_world->goal_mode() != "GALACTIC") return refuse<Answer>("goal allocation requires an initialized galactic function");
    const auto& function = player->functions[function_index];
    const bool global = function.goal->application.contains("GLOBAL");
    const auto* selected = target(target_id);
    if ((global && target_id != 0) || (!global && (!selected
        || std::find(player->targets.begin(), player->targets.end(), target_id) == player->targets.end()
        || !applies(*player, *function.goal, selected)))) return refuse<Answer>("goal allocation target does not match its authored application");
    part.emplace(gc_profile::Phase::goal_alloc_counts);
    galactic_goals::ProposalCounts counts;
    counts.blockers = player->proposal_blocks;
    for (const auto& [name, count] : player->proposal_counts) counts.ordinary[name] = count;
    for (const auto& [name, count] : player->exclusion_counts) counts.exclusions[name] = count;
    if (!galactic_goals::proposable(counts, function.goal_name)) { player->count_refusal(GalacticRefusal::blocked, function_index); return core::Result<Answer>::success({}); }
    part.emplace(gc_profile::Phase::goal_alloc_like);
    Goal goal; goal.function = function_index; goal.target = target_id;
    goal.proposal_frame = static_cast<std::uint64_t>(std::max<std::int64_t>(0, frame_)); // WGA-524
    // GS-04 / WGA-18: only an ACTIVE alike goal culls; the original's cull does not consult the proposed set.
    for (const auto& retained : player->active)
        if (!retained.finished && like(*player, retained, goal)) return core::Result<Answer>::success({});
    part.emplace(gc_profile::Phase::goal_alloc_equation);
    const auto value = run_equation(*function.equation, context_of(*player, selected));
    if (!value) { player->count_refusal(GalacticRefusal::unavailable, function_index); return core::Result<Answer>::success({}); } // unqualified perception remains unavailable
    const auto key = std::pair{function.goal_name, target_id};
    const auto outcomes = player->goal_outcomes.find(key), activations = player->activations.find(key);
    goal.desire = to_single(*value
        + to_single(function.goal->per_failure_desire_adjust * real(recent_failures(outcomes == player->goal_outcomes.end() ? nullptr : &outcomes->second)))
        + to_single(function.goal->per_activation_failure_desire_adjust * real(recent_failures(activations == player->activations.end() ? nullptr : &activations->second))));
    if (!(Real{} < goal.desire)) { player->count_refusal(GalacticRefusal::desire, function_index); return core::Result<Answer>::success({}); }
    part.emplace(gc_profile::Phase::goal_alloc_plans);
    std::vector<std::pair<std::size_t, Real>> candidates;
    Real total{};
    for (const std::size_t index : plan_walk_) {
        const auto& plan = plans_[index];
        const auto enabled = player->galactic_policy.plan_names.find(upper_case(plan.name));
        if (enabled == player->galactic_policy.plan_names.end() || !enabled->second.value
            || std::find(plan.goals.begin(), plan.goals.end(), function.goal_name) == plan.goals.end()) continue;
        Real rate = real(1);
        if (const auto found = player->plan_success.find(index); found != player->plan_success.end() && found->second.second > 0)
            rate = to_single(real(found->second.first) / real(found->second.second));
        const auto weight = to_single(rate + real(1));
        total = to_single(total + weight); candidates.emplace_back(index, total);
    }
    if (candidates.empty()) { player->count_refusal(GalacticRefusal::no_plan, function_index); return core::Result<Answer>::success({}); }
    part.emplace(gc_profile::Phase::goal_alloc_commit);
    // Both potential and running plan IDs share this player's allocator, preventing a
    // reservation from resolving to a different goal after plan attachment. The draw comes from
    // the player's own stream (S9-early).
    if (player->next_goal_id == std::numeric_limits<std::uint64_t>::max()
        || player->next_plan_local >= galactic_id_counter_limit) return refuse<Answer>("galactic goal identity space exhausted");
    const auto draw = stream(*player).uniform(Real{}, total);
    std::vector<Real> totals;
    for (const auto& entry : candidates) totals.push_back(entry.second);
    const auto chosen = candidates[weighted_choice(totals, draw)].first;
    goal.id = player->next_goal_id++;
    goal.potential.emplace(); goal.potential->id = allocate_plan_id(*player).value(); goal.potential->plan = chosen;
    const auto answer = identity(*player, goal, *this);
    native_record_changed(id, 2, goal.id);
    player->proposed.push_back(std::move(goal));
    return core::Result<Answer>::success(answer);
}

// WGA-497/498: select the explicit player's active galactic goal owner, not
// the calling plan's player. Duration conversion uses single-precision seconds.
core::Result<DesireRequest> Engine::make_desire_request(tactical::PlayerId id, std::string name,
    std::uint64_t target_id, Real bonus, Real seconds) const {
    const auto* player = player_ai(id);
    name = upper_case(name);
    if (!player || !player->galactic || !data_.goals.contains(name) || !target(target_id)
        || std::find(player->targets.begin(), player->targets.end(), target_id) == player->targets.end())
        return refuse<DesireRequest>("GiveDesireBonus requires the selected player's goal owner and target");
    const auto delta = static_cast<std::int32_t>(to_single(to_single(seconds) * real(tactical::logical_frames_per_second)));
    if (delta > 0 && frame_ > std::numeric_limits<std::int64_t>::max() - delta)
        return refuse<DesireRequest>("GiveDesireBonus synchronization deadline exceeds the project clock");
    DesireRequest request;
    request.player = id; request.goal_type = std::move(name); request.target = target_id;
    request.bonus = to_single(bonus); request.expiry = frame_ + delta;
    return core::Result<DesireRequest>::success(std::move(request));
}
const Goal* Engine::proposed_desire_goal(const DesireRequest& request) const {
    const auto* player = player_ai(request.player);
    if (!player) return nullptr;
    for (const auto& goal : player->proposed)
        if (goal.target == request.target && player->functions.at(goal.function).goal_name == request.goal_type)
            return &goal;
    return nullptr;
}
core::Result<void> Engine::apply_desire_bonus(const DesireRequest& request, std::uint64_t expected_goal) {
    const auto* found = proposed_desire_goal(request);
    // Bindings read between the two engine barriers. No proposal can change
    // between that read and the ordered poll write; never redirect to a new goal.
    if (!found || found->id != expected_goal)
        return refuse<void>("GiveDesireBonus proposal changed before its ordered poll commit");
    const auto write = native_record_scope();
    native_record_changed(request.player, 2, found->id); mark_native_state_changed();
    auto* player = player_ai(request.player);
    for (auto& goal : player->proposed) if (goal.id == expected_goal) {
        // WGA-500: ordinary raw-desire clamp, after the single-precision sum.
        auto value = to_single(goal.desire + request.bonus);
        const auto ceiling = to_single(real(1000000000000000000LL));
        if (value < Real{}) value = Real{};
        if (ceiling < value) value = ceiling;
        goal.desire = value;
        break;
    }
    return core::Result<void>::success();
}

std::optional<GalacticGoalIdentity> Engine::galactic_goal(tactical::PlayerId id, std::uint64_t goal) const {
    const auto* player = player_ai(id);
    if (!player || !player->galactic) return {};
    const auto* found = goal_in(*player, goal);
    return found && !found->finished ? std::optional{identity(*player, *found, *this)} : std::nullopt;
}
std::vector<GalacticGoalIdentity> Engine::galactic_goals(tactical::PlayerId id) const {
    std::vector<GalacticGoalIdentity> result;
    const auto* player = player_ai(id); if (!player || !player->galactic) return result;
    for (const auto* goals : {&player->active, &player->proposed}) for (const auto& goal : *goals)
        if (!goal.finished) result.push_back(identity(*player, goal, *this));
    return result;
}
std::vector<Engine::GalacticGoalObservation> Engine::galactic_goal_observations(tactical::PlayerId id) const {
    std::vector<GalacticGoalObservation> result;
    const auto* player = player_ai(id); if (!player || !player->galactic) return result;
    for (const auto* goals : {&player->active, &player->proposed}) for (const auto& goal : *goals) {
        if (goal.finished) continue;
        GalacticGoalObservation row;
        row.goal = goal.id; row.target = goal.target; row.running_plan = goal.plan; row.active = goal.active;
        if (goal.function < player->functions.size()) row.function = player->functions[goal.function].goal_name;
        row.desire = numeric::decimal::format_shortest(numeric::ActiveBackend::to_binary64(goal.desire.repr));
        if (goal.potential) {
            row.planned = true; row.plan = plans().at(goal.potential->plan).name;
            const auto& potential = *goal.potential;
            const auto text = [](Real value) { return numeric::decimal::format_shortest(numeric::ActiveBackend::to_binary64(value.repr)); };
            std::size_t existing{}, produced{};
            for (const auto source : potential.sources) (source == 0 ? existing : produced) += 1;
            Real target_total{}, current_total{};
            for (const auto& entry : potential.target_contrast) target_total += entry.force;
            for (const auto& entry : potential.current_contrast) current_total += entry.force;
            row.selection = "valid=" + std::to_string(potential.valid) + " picks=" + std::to_string(potential.units.size())
                + " existing=" + std::to_string(existing) + " produced=" + std::to_string(produced) + " cost=" + text(potential.cost)
                + " threshold=" + text(potential.threshold) + " contrast_target=" + text(target_total) + " contrast_left=" + text(current_total);
        }
        if (const auto* plan = this->plan(goal.plan)) { row.planned = true; row.plan = plans().at(plan->definition).name; }
        result.push_back(std::move(row));
    }
    return result;
}
std::string Engine::galactic_type_name(tactical::TypeId id) const {
    const auto* found = host_->type(id);
    return found ? found->name : std::string{};
}
std::optional<std::uint64_t> Engine::galactic_goal_for_plan(tactical::PlayerId id, std::uint64_t plan) const {
    if (plan == 0) return {};
    const auto* player = player_ai(id); if (!player || !player->galactic) return {};
    for (const auto* goals : {&player->active, &player->proposed}) for (const auto& goal : *goals)
        if (goal.plan == plan || (goal.potential && goal.potential->id == plan)) return goal.id;
    return {};
}
std::optional<std::uint64_t> Engine::galactic_potential_for_goal(tactical::PlayerId id, std::uint64_t goal) const {
    const auto* player = player_ai(id); if (!player || !player->galactic) return {};
    const auto* found = goal_in(*player, goal);
    return found && found->potential ? std::optional{found->potential->id} : std::nullopt;
}
bool Engine::galactic_reservation_valid(tactical::PlayerId id, sim::EntityId object, std::uint64_t potential) const {
    const auto goal = galactic_goal_for_plan(id, potential);
    const auto* player = player_ai(id);
    if (!goal || !player) return false;
    if (galactic_potential_for_goal(id, *goal) != potential) return false;
    const auto found = player->reserved.find(object);
    return found != player->reserved.end() && found->second == *goal;
}
core::Result<std::map<sim::EntityId, std::uint64_t>> Engine::galactic_execution_reservations(tactical::PlayerId id) const {
    using Result = core::Result<std::map<sim::EntityId, std::uint64_t>>;
    const auto* player = player_ai(id);
    if (!player || !player->galactic) return refuse<std::map<sim::EntityId, std::uint64_t>>("execution reservations require a retained galactic player");
    std::map<std::uint64_t, std::uint64_t> plans;
    for (const auto* rows : {&player->active, &player->proposed}) for (const auto& goal : *rows)
        if (goal.potential) plans.emplace(goal.id, goal.potential->id);
    std::map<sim::EntityId, std::uint64_t> result;
    // WGA-56: pending loss/cancel IDs remain owned until the engine releases
    // their goal. Presence is not a reservation lifetime predicate.
    for (const auto& [object, goal] : player->reserved) {
        const auto plan = plans.find(goal);
        if (!object || plan == plans.end()) return refuse<std::map<sim::EntityId, std::uint64_t>>("execution reservation has no retained potential plan");
        result.emplace(object, plan->second);
    }
    return Result::success(std::move(result));
}
core::Result<void> Engine::reserve_galactic_object(tactical::PlayerId id, std::uint64_t goal, sim::EntityId object) {
    const auto native_record_write = native_record_scope();
    native_records_changed(id, {13});
    mark_native_state_changed();
    auto* player = player_ai(id);
    if (!galactic_goal(id, goal) || !host_->view) return refuse<void>("reservation has no live galactic goal/view");
    const auto* unit = host_->view->find(object);
    if (!unit || unit->owner != id) return refuse<void>("reservation requires a present owned object");
    for (const auto& other : players_) {
        if (other.assigned.contains(object)) return refuse<void>("reservation object already assigned to a taskforce");
        if (const auto found = other.reserved.find(object); found != other.reserved.end()
            && (other.player != id || found->second != goal)) return refuse<void>("reservation object belongs to another goal");
    }
    auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
    const auto identity = galactic_goal(id, goal);
    if (actions && actions->qualified_freestore_available() && !player->reserved.contains(object)) {
        if (!identity->potential_plan) return refuse<void>("freestore reservation requires its actual potential plan");
        auto reserved = actions->qualified_freestore().reserve(id, object, identity->potential_plan);
        if (!reserved) return core::Result<void>::failure(reserved.error());
        if (!reserved.value()) return refuse<void>("freestore actor already has a reservation");
    }
    player->reserved[object] = goal;
    return core::Result<void>::success();
}
core::Result<void> Engine::release_galactic_goal(tactical::PlayerId id, std::uint64_t goal) {
    const auto native_record_write = native_record_scope();
    native_records_changed(id, {2, 13});
    mark_native_state_changed();
    auto* player = player_ai(id);
    if (!player || !player->galactic) return refuse<void>("goal release requires a galactic player");
    const auto* found = goal_in(*player, goal);
    if (!found) return refuse<void>("goal release identity is unknown");
    if (found->active || found->plan || found->exclusions_registered || (found->potential && found->potential->funded))
        return refuse<void>("executing/funded goal release requires the composed maintenance consumer");
    auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
    if (actions && actions->qualified_freestore_available() && found->potential)
        actions->qualified_freestore().release(id, found->potential->id);
    std::erase_if(player->reserved, [&](const auto& row) { return row.second == goal; });
    std::erase_if(player->proposed, [&](const auto& row) { return row.id == goal; });
    return core::Result<void>::success();
}
std::map<std::pair<tactical::PlayerId, std::string>, std::uint64_t> Engine::galactic_refusals() const {
    std::map<std::pair<tactical::PlayerId, std::string>, std::uint64_t> out;
    static constexpr std::array<std::string_view, 8> reasons{"goal:", "alloc:", "alloc:", "alloc:", "alloc:", "alloc:", "alloc:", "budget:"};
    static constexpr std::array<std::string_view, 8> suffixes{"", ":blocked", ":desire", ":noplan", ":units", ":time", ":funds", ""};
    for (const auto& player : players_) for (const auto& [row, count] : player.refusals) {
        const auto why = static_cast<std::size_t>(row.first);
        std::string name;
        if (row.first == GalacticRefusal::budget) {
            for (const auto& [category, id] : data_.goal_categories) if (id == row.second) name = category;
        } else if (row.second < player.functions.size()) name = player.functions[row.second].goal_name;
        out[{player.player, std::string(reasons[why]) + name + std::string(suffixes[why])}] += count;
    }
    return out;
}
} // namespace eawr::script::foc::ai
