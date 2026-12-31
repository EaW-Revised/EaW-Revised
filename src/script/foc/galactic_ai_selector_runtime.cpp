#include "eawr/core/gc_profile.hpp"
#include "eawr/vfs/vfs.hpp"
#include "ai_engine_internal.hpp"
#include "galactic_ai_funding.hpp"
#include "galactic_ai_actions.hpp"
#include "ai_learning.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_selection_content.hpp"
#include "galactic_ai_execution_work.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_set>

namespace eawr::script::foc::ai {
using namespace engine_internal;
namespace gc = sim::galactic;
namespace gg = galactic_goals;
namespace {
struct StageKey {
    const PlanDef* plan{};
    gc::PlanetId target{};
    std::string_view policy;
    bool operator<(const StageKey& other) const {
        if (plan != other.plan) return std::less<const PlanDef*>{}(plan, other.plan);
        return std::tie(target, policy) < std::tie(other.target, other.policy);
    }
};
struct ExecutionFacts;
thread_local ExecutionFacts* execution_facts{};
thread_local GalacticExecutionWork completed_execution_work;
// The scope belongs to one ordered player execution turn. Snapshot/input owners
// prevent pointer reuse, and any publication change discards the derived rows.
// Actor predicates, assignments and route arithmetic remain live per read.
struct ExecutionFacts {
    const Engine* engine;
    tactical::PlayerId player;
    ExecutionFacts* previous{execution_facts};
    GalacticExecutionWork work;
    std::shared_ptr<const gc::GalacticSnapshot> snapshot;
    std::shared_ptr<const galactic_ai::WorldInput> input;
    std::map<StageKey, std::shared_ptr<const std::vector<gc::PlanetId>>> stages;
    ExecutionFacts(const Engine* owner, tactical::PlayerId id) : engine(owner), player(id) { execution_facts = this; }
    ~ExecutionFacts() { completed_execution_work = work; execution_facts = previous; }
    void publication(std::shared_ptr<const gc::GalacticSnapshot> next_snapshot,
        std::shared_ptr<const galactic_ai::WorldInput> next_input) {
        if (snapshot != next_snapshot || input != next_input) {
            stages.clear(); snapshot = std::move(next_snapshot); input = std::move(next_input);
        }
    }
};
template<class T> T required(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void required(core::Result<void> result) {
    if (!result) throw std::runtime_error(result.error().message);
}
const sim::PartitionExecutor& executor(const sim::PartitionExecutor* supplied) {
    static const sim::InlineExecutor serial;
    return supplied ? *supplied : serial;
}
gg::ProductionEstimate estimate(const GalacticSelectionInput& input, const PotentialPlan& potential,
    bool magic, bool targeted, Real multiplier, bool linear, const sim::PartitionExecutor& workers,
    gc::PlayerId player) {
    if (!input.complete) return {false, gg::rejected_estimate(), {}, 0};
    std::vector<gg::ProductionRequest> requests;
    requests.reserve(potential.units.size());
    Real seconds{};
    for (std::size_t i = 0; i < potential.units.size(); ++i) {
        if (potential.sources[i] != 2 || magic) continue;
        const auto found = input.types.find(potential.units[i]);
        if (found == input.types.end()) return {false, gg::rejected_estimate(), {}, 0};
        const auto& type = found->second;
        requests.push_back({potential.units[i], type.channel, type.structure || type.base,
            targeted && (type.base || type.instance_allowed) && type.target_build_seconds.has_value(),
            targeted && (type.structure || type.base) ? type.target_build_seconds.value_or(Real{}) : type.build_seconds});
        seconds = to_single(seconds + to_single(type.build_seconds * multiplier));
    }
    if (linear) return {true, seconds, {}, 0};
    return required(gg::estimate_production(input.producers, player, requests, input.reachable, workers));
}
}

GalacticExecutionWork galactic_execution_work() noexcept { return completed_execution_work; }

std::shared_ptr<const GalacticSelectionInput> Engine::galactic_selection(const PlayerAi& player,
    const Goal& goal, const PlanDef& plan) const {
    gc_profile::Scope profile_scope(gc_profile::selection_origin == 1 ? gc_profile::Phase::selection_input_goals
        : gc_profile::selection_origin == 2 ? gc_profile::Phase::selection_input_exec : gc_profile::Phase::selection_input);
    if (!galactic_selection_) return {};
    const auto* at = target(goal.target);
    const auto* goal_type = player.functions.at(goal.function).goal;
    auto& window = selection_window();
    const bool windowed = window.depth != 0 && window.engine == this;
    const auto key = std::make_tuple(static_cast<std::uint64_t>(player.player), static_cast<std::uint64_t>(at ? at->object : 0),
        goal_type, &plan);
    if (windowed) if (const auto kept = window.inputs.find(key); kept != window.inputs.end()) return kept->second;
    auto input = required(galactic_selection_(player.player, at ? at->object : 0, *goal_type, plan));
    // WGA-526: inside a maintenance pass a producer's queue also waits for what the goals kept or started before this one hold.
    if (input && pass_production_ && !pass_production_->empty()) {
        std::shared_ptr<GalacticSelectionInput> waiting;
        for (std::size_t row = 0; row < input->producers.size(); ++row) {
            const auto& producer = input->producers[row];
            const auto held = pass_production_->find({producer.producer, producer.domain});
            if (held == pass_production_->end() || producer.player != player.player) continue;
            if (!waiting) waiting = std::make_shared<GalacticSelectionInput>(*input);
            waiting->producers[row].queue_seconds = required(math::add(producer.queue_seconds, held->second));
        }
        if (waiting) input = std::move(waiting);
    }
    if (windowed && input) window.inputs.emplace(key, input);
    return input;
}

// WGA-526: a goal the pass keeps or starts without a plan holds the build time of each unit it buys at the producer it chose.
void Engine::hold_pass_production(const PlayerAi& player, const Goal& goal) {
    if (!pass_production_ || !player.galactic || !goal.potential || goal.plan != 0 || plans_.at(goal.potential->plan).magic) return;
    const auto& potential = *goal.potential;
    std::shared_ptr<const GalacticSelectionInput> input;
    for (std::size_t unit = 0; unit < potential.units.size(); ++unit) {
        if (potential.sources[unit] != 2 || potential.producers[unit] == 0) continue;
        if (!input) input = galactic_selection(player, goal, plans_.at(potential.plan));
        if (!input || !input->complete) return;
        const auto row = std::find_if(input->producers.begin(), input->producers.end(), [&](const auto& producer) {
            return producer.player == player.player && producer.producer == potential.producers[unit] && producer.type == potential.units[unit];
        });
        if (row == input->producers.end()) continue;
        auto& held = (*pass_production_)[{row->producer, row->domain}];
        held = required(math::add(held, row->build_seconds));
    }
}

std::vector<GalacticSelectionObject> Engine::galactic_freestore(const PlayerAi& player, const Goal& goal, const PlanDef& plan) const {
    gc_profile::Scope profile_scope(gc_profile::selection_origin == 1 ? gc_profile::Phase::selection_input_goals
        : gc_profile::selection_origin == 2 ? gc_profile::Phase::selection_input_exec : gc_profile::Phase::selection_input);
    if (!galactic_freestore_) {
        const auto input = galactic_selection(player, goal, plan);
        return input ? input->freestore : std::vector<GalacticSelectionObject>{};
    }
    const auto* at = target(goal.target);
    return required(galactic_freestore_(player.player, at ? at->object : 0, plan));
}

gg::ProductionEstimate Engine::galactic_estimate(const PlayerAi& player, const Goal& goal,
    const PotentialPlan& potential, bool linear) const {
    gc_profile::Scope profile_scope(gc_profile::Phase::galactic_estimate);
    const auto input = galactic_selection(player, goal, plans_.at(potential.plan));
    if (!input || !input->complete) return {false, gg::rejected_estimate(), {}, 0};
    return estimate(*input, potential, plans_[potential.plan].magic, goal.target != 0,
        player.difficulty.galactic_build_time_multiplier, linear, executor(perception_executor_), player.player);
}

// WGA-527: the production a running goal still waits for, counted from the goal's proposal, against its expected duration:
// the linear build time plus 5 seconds, times the goal's Build_Time_Delay_Tolerance. Nothing waiting counts as no time.
bool Engine::production_overdue(const PlayerAi& player, const Goal& goal) const {
    if (!player.galactic || !goal.potential) return false;
    const auto& type = *player.functions.at(goal.function).goal;
    auto time = goal_production_seconds(player, goal);
    if (Real{} < time) time = to_single(time + to_single(real(static_cast<std::int64_t>(frame_) - static_cast<std::int64_t>(goal.proposal_frame)) / real(fps)));
    else if (!(type.build_time_delay_tolerance < Real{})) return false;
    const auto linear = galactic_estimate(player, goal, *goal.potential, true);
    return linear.feasible && production_time_limit(type, linear.seconds, real(5)) < time;
}

gc::funding::GoalRequest Engine::galactic_funding_request(const PlayerAi& player, const Goal& goal) const {
    const auto& definition = *player.functions.at(goal.function).goal;
    const auto category = data_.goal_categories.find(definition.category);
    if (category == data_.goal_categories.end()) throw std::runtime_error("galactic goal category is not registered");
    gc::funding::GoalRequest out; out.id = goal.id; out.category = category->second;
    if (goal.potential && !goal.plan) {
        out.cost = required(numeric::to_fixed(goal.potential->cost));
        const auto estimate = galactic_estimate(player, goal, *goal.potential, false);
        if (!estimate.feasible) throw std::runtime_error("galactic funding production estimate unavailable");
        out.estimated_seconds = required(numeric::to_fixed(estimate.seconds));
    }
    if (definition.time_limit != real(-1)) out.time_limit = required(numeric::to_fixed(definition.time_limit)); // WGA-346 exact sentinel
    if (goal.plan && player.galactic_funding) {
        const auto ledger = player.galactic_funding->ledger(player.player);
        if (ledger && ledger->goals.contains(goal.id)) {
            const auto& held = ledger->goals.at(goal.id);
            // WGA-21/22: the existing plan uses its saved funding horizon.
            // Its accepted producers need not admit a second copy of its roster.
            out.cost = held.cost; out.estimated_seconds = held.remaining; out.unallocated_resources = held.unallocated;
        } else throw std::runtime_error("running galactic goal requires its retained funding budget");
    }
    // WGA-21/345: selection supplies the unattached goal's paid-roster budget.
    if (!goal.plan) out.proposal_budget = out.cost;
    return out;
}
bool Engine::galactic_fundable(const PlayerAi& player, const Goal& goal, bool activation) const {
    gc_profile::Scope profile_scope(gc_profile::Phase::goal_fund);
    if (!player.galactic_funding || !goal.potential) return false;
    if (!galactic_estimate(player, goal, *goal.potential, false).feasible) return false;
    return required(player.galactic_funding->feasible({player.player, galactic_funding_request(player, goal), activation}));
}
bool Engine::galactic_budgetable(const PlayerAi& player, const Goal& goal) const {
    if (!player.galactic_funding || !goal.potential) return true;
    if (goal.plan) {
        const auto ledger = player.galactic_funding->ledger(player.player);
        if (!ledger || !ledger->goals.contains(goal.id)) return true; // its own budget check ends such a goal
        return required(player.galactic_funding->feasible({player.player, galactic_funding_request(player, goal), true}));
    }
    const auto& definition = *player.functions.at(goal.function).goal;
    const auto category = data_.goal_categories.find(definition.category);
    if (category == data_.goal_categories.end()) throw std::runtime_error("galactic goal category is not registered");
    gc::funding::GoalRequest request; request.id = goal.id; request.category = category->second;
    request.cost = request.proposal_budget = required(numeric::to_fixed(goal.potential->cost));
    if (definition.time_limit != real(-1)) request.time_limit = required(numeric::to_fixed(definition.time_limit));
    const auto affordable = [&](math::Fixed seconds) {
        request.estimated_seconds = seconds;
        return required(player.galactic_funding->feasible({player.player, request, true}));
    };
    // The money counted rises or falls steadily with the build time, so equal answers at both ends hold for any estimate and
    // the production estimate is read only when it decides.
    const bool at_once = affordable({});
    if (request.time_limit && affordable(*request.time_limit) == at_once) return at_once;
    const auto estimate = galactic_estimate(player, goal, *goal.potential, false);
    return estimate.feasible ? affordable(required(numeric::to_fixed(estimate.seconds))) : at_once;
}
void Engine::begin_galactic_maintenance(PlayerAi& player) {
    auto* owner = dynamic_cast<GalacticFunding*>(player.galactic_funding.get());
    if (!owner) throw std::runtime_error("galactic maintenance requires the retained funding owner");
    const auto current = owner->ledger(player.player);
    if (!current) throw std::runtime_error("galactic maintenance requires an initialized funding ledger");
    std::vector<EvaluatedFundingWeight> weights;
    std::vector<FundingEquationOutput> outputs;
    std::vector<std::size_t> evaluated;
    for (const auto& [name, setting] : player.galactic_policy.equations) {
        const auto category = data_.goal_categories.find(name);
        if (category == data_.goal_categories.end()) throw std::runtime_error("galactic funding category is not registered");
        if (!current->categories.contains(category->second)) throw std::runtime_error("galactic maintenance requires an existing funding category");
        if (!setting.value.empty()) {
            const auto value = evaluate(setting.value, player.player, nullptr);
            if (!value) player.count_refusal(GalacticRefusal::budget, category->second);
            // WGA-421: a present failed equation preserves its caller's current
            // share. An absent equation remains distinct and resets to zero.
            outputs.push_back({category->second, value});
            evaluated.push_back(weights.size());
        }
        weights.push_back({category->second, std::nullopt});
    }
    const auto converted = required(funding_equation_weights(current.get(), outputs));
    for (std::size_t index = 0; index < evaluated.size(); ++index) weights[evaluated[index]].weight = converted[index];
    required(owner->begin_maintenance(player.player, weights));
}

// WGA-58..60/66: proposal layout and synchronized choices commit in authored
// order. Each scoring pass partitions immutable candidate contributions; the
// ordered selected roster determines the next pass's counts and queue estimate.
bool Engine::select_galactic_units(PlayerAi& player, const Goal& goal, PotentialPlan& potential, const bool initial) {
    gc_profile::Scope profile_scope(gc_profile::Phase::selection);
    const auto native_record_write = native_record_scope();
    native_record_changed(player.player, 2, goal.id); native_record_changed(player.player, 3, goal.id);
    mark_native_state_changed();
    const auto& plan = plans_.at(potential.plan);
    const auto input = galactic_selection(player, goal, plan);
    potential.valid = false;
    if (!input || !input->complete || !input->reachable || plan.taskforces.empty()) return false;
    // HA-01/HA-04: only nonempty forces enable extra hero attachment. A
    // declared team remains eligible when that extra-attach path is closed.
    bool hero_attachment = input->attachment_allowed.empty();
    for (std::size_t index = 0; index < input->attachment_allowed.size() && index < plan.taskforces.size(); ++index)
        if (!plan.taskforces[index].teams.empty()) hero_attachment |= input->attachment_allowed[index].first;
    const auto contrast_factor = [&](const AiType& type, std::uint64_t category) {
        if (!plan.galactic_contrast_qualified) return average_contrast(*host_, type, category);
        const auto found = plan.galactic_contrast.find(category);
        if (found == plan.galactic_contrast.end()) return Real{};
        Real sum{}; std::uint32_t count{}; bool matched{};
        for (const auto& entry : found->second) {
            if (entry.type) { if (*entry.type == type.type_id) return entry.weight; continue; }
            if (!(entry.category_bits & type.category_bits)) continue;
            matched = true;
            if (entry.weight != real(1)) { sum += entry.weight; ++count; }
        }
        return count ? sum / real(count) : matched ? real(1) : Real{};
    };
    const auto clear_roster = [&] {
        potential.units.clear(); potential.freestore.clear(); potential.sources.clear();
        potential.producers.clear(); potential.pool_tokens.clear(); potential.taskforce_of_unit.clear(); potential.team_of_unit.clear();
        potential.places.emplace(); // none filled yet, which is not the same as a plan without this record
        potential.cost = {};
    };
    clear_roster();
    potential.target_contrast.clear();
    const auto history = player.plan_outcomes.find({potential.plan, goal.target});
    const Real adjustment = to_single(real(recent_failures(history == player.plan_outcomes.end() ? nullptr : &history->second)) * plan.per_failure_contrast_adjust);
    const auto maximum = to_single(plan.max_contrast + adjustment);
    const auto minimum = to_single(plan.min_contrast + adjustment);
    potential.threshold = goal.target && !plan.ignore_target && Real{} < maximum ? to_single(real(1) - minimum / maximum) : Real{};
    if (goal.target && !plan.ignore_target) for (const auto& row : input->contrast) {
        const auto force = input->unscaled_domain_totals
            ? row.category ? row.force * ((plan.max_contrast + adjustment) * player.difficulty.galactic_contrast_multiplier) : row.force
            : to_single(row.force * to_single(maximum * player.difficulty.galactic_contrast_multiplier));
        potential.target_contrast.push_back({row.category, force});
    }
    potential.current_contrast = potential.target_contrast;
    struct Slot { std::size_t force{}, team{}; std::int32_t count{}; Real cost{}; };
    std::vector<Slot> slots;
    std::vector<gc::TypeId> proposals;
    const auto proposal_type = [&](gc::TypeId type) {
        const auto found = input->proposal_substitutions.find(type);
        return found == input->proposal_substitutions.end() ? type : found->second;
    };
    std::vector<std::set<gc::TypeId>> slot_named; // WGA-443: the types a team names itself, without their carriers
    std::vector<std::unordered_set<gc::TypeId>> slot_type_sets; // the proposals each team can take, their carriers among them
    // WGA-510: a type is proposed once, and has one team entry for each team type that proposes it, in the order they are met: the
    // type itself, and each type it carries. Two types of one team that share a carrier give that ship the team twice.
    std::vector<std::vector<std::size_t>> teams; // per proposal
    std::unordered_set<gc::TypeId> proposed;
    const auto propose_for = [&](gc::TypeId type, std::size_t slot) {
        if (!input->types.contains(type)) return;
        if (proposed.insert(type).second) { proposals.push_back(type); teams.emplace_back(); }
        slot_type_sets[slot].insert(type);
        teams[static_cast<std::size_t>(std::find(proposals.begin(), proposals.end(), type) - proposals.begin())].push_back(slot);
    };
    for (std::size_t f = 0; f < plan.taskforces.size(); ++f) for (std::size_t t = 0; t < plan.taskforces[f].teams.size(); ++t) {
        const auto slot = slots.size();
        slots.push_back({f, t, 0});
        slot_type_sets.emplace_back();
        auto& named = slot_named.emplace_back();
        for (const auto authored : plan.taskforces[f].teams[t].types) {
            const auto type = proposal_type(authored);
            named.insert(type);
            if (input->foreign_types.contains(authored)) continue;
            propose_for(type, slot);
            // The ships that carry this type, in load order.
            if (const auto carriers = input->proposal_carriers.find(authored); carriers != input->proposal_carriers.end())
                for (const auto carrier : carriers->second) propose_for(carrier, slot);
        }
    }
    // WGA-60: one start per proposal, a position in its entries. It holds for every pick and for the units a pick brings.
    std::vector<std::size_t> starts(proposals.size());
    for (std::size_t i = 0; i < proposals.size(); ++i)
        if (teams[i].size() > 1) starts[i] = static_cast<std::size_t>(stream(player).range(0, static_cast<std::int32_t>(teams[i].size()) - 1));
    // The sides a proposal can join, [0] main and [1] escort: those of all its teams, with or without room (PL-34).
    std::vector<std::array<bool, 2>> joins(proposals.size());
    for (std::size_t i = 0; i < proposals.size(); ++i) for (std::size_t s = 0; s < slots.size(); ++s)
        if (slot_type_sets[s].contains(proposals[i])) joins[i][plan.taskforces[slots[s].force].escort ? 1 : 0] = true;
    std::vector<std::int32_t> force_size(plan.taskforces.size());
    std::vector<Real> force_power(plan.taskforces.size());
    std::vector<std::uint64_t> force_categories(plan.taskforces.size());
    Real current_cost{};
    const auto needs = [&] {
        if (current_cost < input->minimum_cost) return true;
        for (const auto& slot : slots) if (slot.count < plan.taskforces[slot.force].teams[slot.team].min_count) return true;
        for (std::size_t f = 0; f < force_size.size(); ++f)
            if (force_size[f] < plan.taskforces[f].minimum_size || force_power[f] < plan.taskforces[f].minimum_force) return true;
        for (auto category : plan.required_categories)
            if (std::none_of(force_categories.begin(), force_categories.end(), [&](auto bits) { return (bits & category) != 0; })) return true;
        return false;
    };
    // WGA-252: classified breakdown is a weighted residual sum per domain;
    // category zero is checked separately by the zero-weight fallback.
    const auto breakdown_met = [&](bool escort, gc::ProductionDomain channel) {
        Real total{}, unmatched{};
        for (std::size_t row = 0; row < input->contrast.size(); ++row)
            if (input->contrast[row].escort == escort && input->contrast[row].channel == channel && input->contrast[row].category)
                total = to_single(total + potential.target_contrast[row].force);
        if (Real{} < total) for (std::size_t row = 0; row < input->contrast.size(); ++row) {
            if (input->contrast[row].escort != escort || input->contrast[row].channel != channel || !input->contrast[row].category) continue;
            const auto target_force = potential.target_contrast[row].force;
            const auto current = potential.current_contrast[row].force;
            if (Real{} < target_force && Real{} < current)
                unmatched = to_single(unmatched + to_single(to_single(current / target_force) * to_single(target_force / total)));
        }
        return !(potential.threshold < unmatched);
    };
    // WGA-508 (plan validity): a domain counts as attempted once a proposal has a positive effectiveness against a
    // classified target row of a side it can join. An attempted domain refuses the plan when its classified breakdown (above) is
    // unmet, or when the total force left over the total force of the target exceeds the contrast threshold (main and escort
    // totals). A domain that nothing attempted is left out of both tests.
    std::array<bool, 2> attempted{};
    const auto domain_unmet = [&](bool escort, gc::ProductionDomain channel) {
        const bool classified_met = breakdown_met(escort, channel);
        const auto unmet = [&](Real target_total, Real unmatched_total) {
            return gg::contrast_domain_unmet(classified_met, attempted[static_cast<std::size_t>(channel)],
                target_total, unmatched_total, potential.threshold);
        };
        for (std::size_t row = 0; row < input->contrast.size(); ++row) {
            if (input->contrast[row].category || input->contrast[row].escort != escort || input->contrast[row].channel != channel) continue;
            if (unmet(potential.target_contrast[row].force, potential.current_contrast[row].force)) return true;
        }
        return unmet({}, {}); // a target without a total row still has its classified test
    };
    const auto deficits = [&] {
        for (const bool escort : {false, true}) for (const auto channel : {gc::ProductionDomain::ground, gc::ProductionDomain::space})
            if (domain_unmet(escort, channel)) return true;
        return false;
    };
    // Whether a side (main or escort) has the strength it needs: its classified breakdown in every attempted domain.
    const auto side_met = [&](bool escort) {
        for (const auto channel : {gc::ProductionDomain::ground, gc::ProductionDomain::space})
            if (attempted[static_cast<std::size_t>(channel)] && !breakdown_met(escort, channel)) return false;
        return true;
    };
    const auto has_side = [&](bool escort) {
        return std::any_of(plan.taskforces.begin(), plan.taskforces.end(), [&](const auto& force) { return force.escort == escort; });
    };
    const bool two_sides = !potential.target_contrast.empty() && has_side(false) && has_side(true);
    std::set<sim::EntityId> used;
    std::vector<bool> erased(proposals.size());
    Real remaining = input->remaining_population;
    auto structure_slots = input->remaining_structure_slots_by_channel;
    std::map<gc::TypeId, std::uint32_t> selected_structures;
    const auto ledger = player.galactic_funding ? player.galactic_funding->ledger(player.player) : nullptr;
    const auto category = data_.goal_categories.find(player.functions.at(goal.function).goal->category);
    if (!ledger || category == data_.goal_categories.end() || !ledger->categories.contains(category->second)) return false;
    const auto& budget = ledger->categories.at(category->second);
    const Real cash = numeric::from_fixed(budget.available_cash);
    const Real income = numeric::from_fixed(budget.available_income);
    const auto time_limit = player.functions.at(goal.function).goal->time_limit;
    const auto resources = [&](Real seconds) {
        if (!(time_limit < Real{})) seconds = std::min(seconds, time_limit);
        return std::max(to_single(cash + to_single(income * std::max(seconds, Real{}))), Real{});
    };
    Real current_budget = resources(Real{});
    Real current_seconds{};
    Real max_path{};
    struct FreeCursor {
        std::vector<const GalacticSelectionObject*> rows;
        std::size_t next{};
    };
    std::map<gc::TypeId, FreeCursor> free_by_type;
    std::set<gc::TypeId> scripted_heroes; // WGA-489: the first pool object of the type answers for it
    for (const auto& row : input->freestore) {
        max_path = std::max(max_path, row.path_cost);
        if (!plan.allow_free_store) continue;
        const auto* unit = host_->view->find(row.object);
        if (!unit || unit->owner != player.player || player.assigned.contains(row.object)) continue;
        // PL-21: the proposal's first selection still offers a unit another goal holds; a later one does not.
        const auto held = player.reserved.find(row.object);
        if (!initial && held != player.reserved.end() && held->second != goal.id) continue;
        // WGA-312: proposals match the retained original pool type.
        auto& rows = free_by_type[row.type].rows;
        if (rows.empty() && row.hero_script) scripted_heroes.insert(row.type);
        rows.push_back(&row);
    }
    for (auto& [type, cursor] : free_by_type) {
        static_cast<void>(type);
        // WGA-60: equal costs keep the publication's ascending identity order.
        std::stable_sort(cursor.rows.begin(), cursor.rows.end(), [](const auto* a, const auto* b) {
            return a->path_cost < b->path_cost;
        });
    }
    // Producers are grouped once per input; every estimate below reads the same rows.
    const gg::ProducerIndex producer_index(input->producers, player.player);
    // The committed production requests as a running fold: a candidate is one more request on top of it.
    gg::ProductionFold production_fold(producer_index);
    // The mean build-plus-queue time of a type is fixed for this input.
    std::map<std::pair<gc::TypeId, gc::ProductionDomain>, Real> single_type_means;
    std::map<gc::TypeId, std::uint32_t> selected_counts;
    const auto production_request = [&](gc::TypeId type) {
        const auto& facts = input->types.at(type);
        return gg::ProductionRequest{type, facts.channel, facts.structure || facts.base,
            goal.target && (facts.base || facts.instance_allowed) && facts.target_build_seconds.has_value(),
            goal.target && (facts.structure || facts.base) ? facts.target_build_seconds.value_or(Real{}) : facts.build_seconds};
    };
    // WGA-508: the proposals mark the attempted domains before any budget, team or production filter. Total force (category zero)
    // and the rows of a side the proposal cannot join mark nothing.
    if (potential.target_contrast.size() == input->contrast.size()) for (std::size_t i = 0; i < proposals.size(); ++i) {
        const auto* info = host_->type(proposals[i]);
        if (!info) continue;
        const auto& facts = input->types.at(proposals[i]);
        for (std::size_t row = 0; row < input->contrast.size(); ++row) {
            if (!input->contrast[row].category || !joins[i][input->contrast[row].escort ? 1 : 0]
                || !(Real{} < potential.target_contrast[row].force)) continue;
            const auto factor = to_single(contrast_factor(*info, input->contrast[row].category)
                * (input->contrast[row].channel == gc::ProductionDomain::ground ? facts.terrain_effectiveness : real(1)));
            if (Real{} < factor) attempted[static_cast<std::size_t>(input->contrast[row].channel)] = true;
        }
    }
    // #13232: a selection the hang guard stopped is not run again while everything the loop below reads is as it was. What a run
    // draws before the loop (the team starts) is drawn already, so the player's random stream moves as with a new run.
    const auto loop_reads = [&] {
        GalacticStoppedSelection::Reads reads;
        reads.cash = cash; reads.income = income; reads.time_limit = time_limit; reads.threshold = potential.threshold;
        for (const auto& row : potential.target_contrast) reads.target_forces.push_back(row.force);
        for (const auto& [type, cursor] : free_by_type) {
            static_cast<void>(type);
            for (const auto* row : cursor.rows)
                reads.units.push_back({row->object, host_->view->find(row->object)->health, !initial && player.reserved.contains(row->object)});
        }
        for (const auto proposal : proposals) {
            const auto& facts = input->types.at(proposal);
            reads.survival.push_back(facts.survival_type.empty() ? facts.survival : learning::survival(player, facts.survival_type));
        }
        reads.starts = starts;
        return reads;
    };
    const GalacticStoppedSelection::Key stopped_key{potential.plan, goal.function, goal.target};
    auto& remembered = player.stopped_selections;
    if (const auto stopped = std::find_if(remembered.begin(), remembered.end(), [&](const auto& row) { return row.first == stopped_key; });
            stopped != remembered.end()) {
        if (stopped->second->input == *input && stopped->second->reads == loop_reads()) {
            potential.current_contrast = stopped->second->current_contrast;
            return false;
        }
        remembered.erase(stopped);
    }
    const auto stream_before = stream(player).seed();
    std::vector<std::vector<std::size_t>> garrison_rows(proposals.size());
    for (std::size_t i = 0; i < proposals.size(); ++i) garrison_rows[i].resize(input->types.at(proposals[i]).garrisons.size());
    GalacticSelectionHangGuard hang_guard{endless_selections_.limit};
    std::optional<Real> longest_build; // read only once a pick changes nothing
    for (;;) {
        // WGA-443: while only one side of a plan with an escort group lacks strength, its places are filled first. Read before the
        // pick; it holds for the chosen unit and the units it brings, and plays no part in the choice itself.
        std::optional<bool> short_side; // true: the escort side
        if (two_sides) if (const bool main_met = side_met(false); main_met != side_met(true)) short_side = main_met;
        // The first of a proposal's teams, from its drawn start, that `takes` accepts; slots.size() without one.
        const auto first_team = [&](std::size_t proposal, const auto& takes) {
            const auto& own = teams[proposal];
            for (std::size_t step = 0; step < own.size(); ++step)
                if (const auto s = own[(starts[proposal] + step) % own.size()]; takes(s)) return s;
            return slots.size();
        };
        std::vector<gg::SelectionCandidate> candidates(proposals.size());
        std::vector<sim::EntityId> objects(proposals.size()), factories(proposals.size());
        std::vector<std::size_t> allocations(proposals.size(), slots.size()), contrast_rows(proposals.size(), input->contrast.size());
        std::vector<Real> excess;
        std::vector<std::size_t> production_rows;
        for (std::size_t i = 0; i < proposals.size(); ++i) {
            auto& candidate = candidates[i]; candidate.type = proposals[i];
            candidate.selected_count = selected_counts[proposals[i]];
            auto stage = [&](gg::SelectionStage which, Real weight, bool permanent = false) {
                candidate.stages[static_cast<std::size_t>(which)] = {weight, permanent};
            };
            if (erased[i]) { stage(gg::SelectionStage::freestore, gg::rejected_estimate(), true); continue; }
            const auto& facts = input->types.at(proposals[i]);
            const bool hero_stage = (facts.hero && (facts.special_weapon || hero_attachment))
                || (hero_attachment && scripted_heroes.contains(proposals[i]));
            const auto* info = host_->type(proposals[i]);
            if (!info) { stage(gg::SelectionStage::freestore, gg::rejected_estimate(), true); continue; }
            const GalacticSelectionObject* best{};
            if (const auto found = free_by_type.find(proposals[i]); found != free_by_type.end()) {
                auto& cursor = found->second;
                while (cursor.next < cursor.rows.size() && used.contains(cursor.rows[cursor.next]->object)) ++cursor.next;
                if (cursor.next < cursor.rows.size()) best = cursor.rows[cursor.next];
            }
            if (best) {
                objects[i] = best->object;
                // WGA-60: a unit another goal holds keeps its distance weight in that first selection.
                stage(gg::SelectionStage::freestore, gg::freestore_preference(best->path_cost, max_path, best->garrison,
                    !initial && player.reserved.contains(best->object)));
            }
            // WGA-60: no tactical reserve pool. Ordinary production uses C's
            // feasibility resources; activation uses available resources later.
            if (!best && !plan.magic) {
                if ((facts.structure || facts.base) && goal.target && (!facts.target_cost || !facts.target_build_seconds)) {
                    stage(gg::SelectionStage::budget, gg::rejected_estimate(), true); continue;
                }
                Real available = current_budget;
                if (current_seconds == Real{}) {
                    Real horizon = (facts.structure || facts.base) && goal.target ? *facts.target_build_seconds
                        : to_single(facts.build_seconds / real(2));
                    if (!(time_limit < Real{})) horizon = std::min(horizon, time_limit);
                    available = to_single(available + to_single(income * horizon));
                }
                const auto candidate_cost = (facts.structure || facts.base) && goal.target ? *facts.target_cost : facts.cost;
                if (available < to_single(potential.cost + candidate_cost)) stage(gg::SelectionStage::budget, gg::rejected_estimate());
            }
            if (candidate.stages[static_cast<std::size_t>(gg::SelectionStage::budget)].weight == gg::rejected_estimate()) continue;
            stage(gg::SelectionStage::tech, !best && facts.tech > input->player_tech
                ? gg::rejected_estimate() : to_single(real(2) * real(facts.tech) / real(5)), !best && facts.tech > input->player_tech);
            if (candidate.stages[static_cast<std::size_t>(gg::SelectionStage::tech)].weight == gg::rejected_estimate()) continue;
            // WGA-60: the score and the team are two separate scans. The first of its teams in plan order that can still take
            // the unit gives the score; the first with room from the drawn start is recorded for it.
            const auto admits = [&](const Slot& slot) {
                return !facts.special_weapon || slot.force >= input->attachment_allowed.size()
                    || input->attachment_allowed[slot.force].second;
            };
            Real team_weight = gg::rejected_estimate();
            for (const auto s : teams[i]) {
                const auto& slot = slots[s]; const auto& team = plan.taskforces[slot.force].teams[slot.team];
                if (!admits(slot)) continue;
                if (team.percentage_based) {
                    // WGA-60: ignored-target percentage teams use cost and the
                    // target budget; ordinary targeted teams contribute one.
                    if (plan.ignore_target && !(to_single(slot.cost + facts.cost)
                        < to_single(resources(Real{}) * real(team.percentage) / real(100)))) continue;
                    team_weight = real(1); break;
                }
                if (slot.count < team.max_count) {
                    team_weight = to_single(real(1) - real(slot.count) / real(team.max_count)); break;
                }
            }
            allocations[i] = first_team(i, [&](std::size_t s) {
                const auto& slot = slots[s]; const auto& team = plan.taskforces[slot.force].teams[slot.team];
                return admits(slot) && (team.percentage_based || slot.count < team.max_count);
            });
            stage(gg::SelectionStage::team, team_weight);
            if (team_weight == gg::rejected_estimate()) continue;
            if (best) stage(gg::SelectionStage::production, real(1) / real(2));
            else if ((facts.structure && (!goal.target || !facts.instance_allowed || selected_structures[proposals[i]] >= facts.instance_remaining
                    || !structure_slots[static_cast<std::size_t>(facts.channel)])) || (plan.magic && !facts.magic_allowed)
                || (!plan.magic && input->population_check && remaining < facts.population))
                stage(gg::SelectionStage::production, gg::rejected_estimate(), true);
            else if (plan.magic) stage(gg::SelectionStage::production, stream(player).uniform(Real{}, real(1)));
            else {
                const auto production = required(production_fold.probe(production_request(proposals[i]),
                    executor(perception_executor_)));
                if (!production.feasible) stage(gg::SelectionStage::production, gg::rejected_estimate(), true);
                else {
                    factories[i] = facts.structure || facts.base ? target(goal.target)->object : production.producer;
                    Real mean = facts.build_seconds;
                    if (!(facts.structure || facts.base)) {
                        const auto key = std::make_pair(proposals[i], facts.channel);
                        auto found = single_type_means.find(key);
                        if (found == single_type_means.end())
                            found = single_type_means.emplace(key, required(gg::estimate_single_type(
                                input->producers, player.player, proposals[i], facts.channel, executor(nullptr)))).first;
                        mean = found->second;
                    }
                    // WGA-482: admitted base production starts at zero excess,
                    // then subtracts the type's raw build time before normalization.
                    excess.push_back(facts.base ? -facts.build_seconds : facts.structure ? facts.build_seconds
                        : to_single(mean - facts.build_seconds)); production_rows.push_back(i);
                }
            }
            if (candidate.stages[static_cast<std::size_t>(gg::SelectionStage::production)].weight == gg::rejected_estimate()) continue;
            if (hero_stage) stage(gg::SelectionStage::hero,
                !facts.hero_containment_allowed || to_single(facts.hero_weight + facts.escort_weight) < real(-100)
                || (Real{} < facts.hero_maximum_cost && facts.hero_maximum_cost < current_cost)
                || (Real{} < facts.hero_minimum_cost && current_cost < facts.hero_minimum_cost)
                ? gg::rejected_estimate() : to_single(facts.hero_weight + facts.escort_weight), true);
            if (candidate.stages[static_cast<std::size_t>(gg::SelectionStage::hero)].weight == gg::rejected_estimate()) continue;
            stage(gg::SelectionStage::terrain, facts.terrain_allowed ? facts.terrain_effectiveness : gg::rejected_estimate(), !facts.terrain_allowed);
            if (!facts.terrain_allowed) continue;
            Real contrast_weight{};
            if (!hero_stage && plan.ignore_target) contrast_weight = stream(player).uniform(Real{}, to_single(info->combat_power / real(500)));
            else if (!hero_stage) {
                const auto* unit = best ? host_->view->find(best->object) : nullptr;
                const Real power = to_single(info->combat_power * (unit ? unit->health : real(1)));
                for (const bool escort : {false, true}) if (joins[i][escort ? 1 : 0]) for (std::size_t row = 0; row < potential.current_contrast.size(); ++row) {
                    if (input->contrast[row].channel != facts.channel || input->contrast[row].escort != escort) continue;
                    const Real deficit = potential.current_contrast[row].force;
                    if (!(Real{} < deficit) || (!best && !(potential.target_contrast[row].force * potential.threshold < deficit))) continue;
                    const auto effectiveness = contrast_factor(*info, input->contrast[row].category);
                    const auto applied = to_single(power * effectiveness);
                    if (!(Real{} < effectiveness) || !(Real{} < applied)) continue;
                    if (!best && input->population_check && Real{} < facts.population
                        && potential.target_contrast[row].force * potential.threshold < deficit - applied * real(truncate(remaining / facts.population))) continue;
                    const auto ratio = to_single(std::max(to_single(deficit - applied), Real{}) / std::max(deficit, applied));
                    const auto weight = to_single(std::max(to_single(real(1) - to_single(ratio * ratio)), Real{}) * effectiveness);
                    if (contrast_weight < weight) { contrast_weight = weight; contrast_rows[i] = row; }
                }
                // WGA-251: each garrison contributes its own positive best
                // contrast score; the freestore garrison bonus is independent.
                for (std::size_t garrison = 0; garrison < facts.garrisons.size(); ++garrison) {
                    const auto& spawned = facts.garrisons[garrison];
                    const auto* spawned_type = host_->type(spawned.type);
                    if (!spawned_type) throw std::runtime_error("qualified galactic garrison type absent");
                    Real preference{};
                    garrison_rows[i][garrison] = input->contrast.size();
                    for (std::size_t row = 0; row < input->contrast.size(); ++row) {
                        if (input->contrast[row].escort || (spawned.all_main_domains
                            ? !input->contrast[row].category : input->contrast[row].channel != spawned.channel)) continue;
                        const auto deficit = spawned.all_main_domains ? to_single(potential.current_contrast[row].force) : potential.current_contrast[row].force;
                        const auto limit = spawned.all_main_domains ? to_single(to_single(potential.target_contrast[row].force) * potential.threshold)
                            : potential.target_contrast[row].force * potential.threshold;
                        if (!(Real{} < deficit) || (!best && !(limit < deficit))) continue;
                        const auto average = contrast_factor(*spawned_type, input->contrast[row].category);
                        const auto effectiveness = spawned.all_main_domains
                            ? to_single(to_single(average) * to_single(spawned.terrain_effectiveness)) : average;
                        const auto applied = to_single(spawned.power * effectiveness);
                        if (!(Real{} < effectiveness) || !(Real{} < applied)) continue;
                        if (spawned.all_main_domains && !best && input->population_check && Real{} < spawned.population
                            && limit < to_single(deficit - to_single(applied * real(truncate(remaining / spawned.population))))) continue;
                        const auto ratio = to_single(std::max(to_single(deficit - applied), Real{}) / std::max(deficit, applied));
                        const auto weight = to_single(std::max(to_single(real(1) - to_single(ratio * ratio)), Real{}) * effectiveness);
                        if (preference < weight) { preference = weight; garrison_rows[i][garrison] = row; }
                    }
                    contrast_weight = to_single(contrast_weight + preference);
                }
                if (!(Real{} < contrast_weight)) {
                    const auto missing_category = std::any_of(plan.required_categories.begin(), plan.required_categories.end(), [&](auto category_bits) {
                        return (info->category_bits & category_bits) && std::none_of(force_categories.begin(), force_categories.end(), [&](auto present) { return (present & category_bits) != 0; });
                    });
                    // Retail: the zero-weight escapes apply only once a side the unit can join has its classified breakdown met in
                    // every attempted domain. One such side is enough for a needed cost or category and for a minimum of any team or
                    // TaskForce this unit can join, also on the side that is still short (PL-26). Unclassified force counts per side.
                    const auto has_strength = [&](bool escort) { return joins[i][escort ? 1 : 0] && side_met(escort); };
                    const auto unclassified_left = [&](bool escort) {
                        if (!has_strength(escort) || !breakdown_met(escort, facts.channel)) return false;
                        for (std::size_t row = 0; row < input->contrast.size(); ++row)
                            if (!input->contrast[row].category && input->contrast[row].channel == facts.channel
                                && input->contrast[row].escort == escort && Real{} < potential.current_contrast[row].force) return true;
                        return false;
                    };
                    const auto below_minimum = [&](std::size_t s) {
                        const auto& slot = slots[s]; const auto& force = plan.taskforces[slot.force]; const auto& team = force.teams[slot.team];
                        return (!team.percentage_based && slot.count < team.min_count)
                            || force_size[slot.force] < force.minimum_size || force_power[slot.force] < force.minimum_force;
                    };
                    if (!(has_strength(false) || has_strength(true)) || !(current_cost < input->minimum_cost || missing_category
                            || unclassified_left(false) || unclassified_left(true) || std::any_of(teams[i].begin(), teams[i].end(), below_minimum)))
                        contrast_weight = gg::rejected_estimate();
                }
            }
            stage(gg::SelectionStage::contrast, contrast_weight);
            stage(gg::SelectionStage::survival, facts.survival_type.empty() ? facts.survival : learning::survival(player, facts.survival_type));
        }
        const auto preferences = gg::production_preferences(excess);
        for (std::size_t i = 0; i < preferences.size(); ++i)
            candidates[production_rows[i]].stages[static_cast<std::size_t>(gg::SelectionStage::production)].weight = preferences[i];
        // These short folds belong to the ordered decision pass. Bulk producer
        // estimates above remain independent worker jobs over copied inputs.
        const auto scores = required(gg::score_candidates(candidates, static_cast<std::uint32_t>(potential.units.size()), executor(nullptr)));
        for (std::size_t i = 0; i < erased.size(); ++i) erased[i] = erased[i] || scores.candidates[i].removed;
        if (!scores.best) break;
        const auto chosen = *scores.best; const auto type = proposals[chosen]; const auto& facts = input->types.at(type);
        if (allocations[chosen] == slots.size()) break;
        const auto& slot = slots[allocations[chosen]];
        // For the hang guard: whether this pick changes anything a later refusal reads, besides the money. A paid pick under a time
        // limit counts as a change, since money always ends those.
        const bool paid = !plan.magic && Real{} < facts.cost;
        bool changed = objects[chosen] || facts.structure || (paid && !(time_limit < Real{}))
            || (!plan.magic && input->population_check && Real{} < facts.population)
            || (Real{} < facts.cost && (current_cost < input->minimum_cost || Real{} < facts.hero_maximum_cost));
        const auto contrast_before = potential.current_contrast;
        const auto categories_before = force_categories[slot.force];
        const auto seconds_before = current_seconds;
        current_cost = to_single(current_cost + facts.cost);
        ++selected_counts[type];
        if (!objects[chosen] && !plan.magic) required(production_fold.commit(production_request(type), executor(perception_executor_)));
        potential.units.push_back(type); potential.freestore.push_back(objects[chosen]);
        potential.sources.push_back(objects[chosen] ? 0 : 2); potential.producers.push_back(factories[chosen]); potential.pool_tokens.push_back(0);
        potential.taskforce_of_unit.push_back(slot.force); potential.team_of_unit.push_back(slot.team);
        const auto* info = host_->type(type);
        const auto* unit = objects[chosen] ? host_->view->find(objects[chosen]) : nullptr;
        const auto power = to_single(info->combat_power * (unit ? unit->health : real(1)));
        // WGA-443: the unit, then each unit it brings, joins the first of its teams from the drawn start that names the type and
        // has room, on the side that lacks strength before the other. That can be another team than the recorded one. A carrier
        // proposed for its squadrons takes no place in their team; the squadrons do. Categories always match.
        const auto fill = [&](std::size_t s) { potential.places->push_back({slots[s].force, slots[s].team, potential.units.size() - 1}); };
        const auto join = [&](const gc::TypeId member, const Real cost, const Real force) {
            const auto room = [&](std::size_t candidate) {
                const auto& open = slots[candidate]; const auto& team = plan.taskforces[open.force].teams[open.team];
                return slot_named[candidate].contains(member) && (team.percentage_based || open.count < team.max_count);
            };
            auto s = slots.size();
            if (short_side) s = first_team(chosen, [&](std::size_t candidate) {
                return plan.taskforces[slots[candidate].force].escort == *short_side && room(candidate);
            });
            if (s == slots.size()) s = first_team(chosen, room);
            if (s == slots.size()) return false;
            auto& own = slots[s]; const auto& joined = plan.taskforces[own.force]; const auto& team = joined.teams[own.team];
            changed |= !team.percentage_based || force_size[own.force] < joined.minimum_size
                || (Real{} < force && force_power[own.force] < joined.minimum_force)
                || (plan.ignore_target && Real{} < cost
                    && own.cost < to_single(resources(Real{}) * real(team.percentage) / real(100)));
            ++own.count; own.cost = to_single(own.cost + cost);
            ++force_size[own.force]; force_power[own.force] = to_single(force_power[own.force] + force);
            fill(s);
            return true;
        };
        force_categories[slot.force] |= info->category_bits;
        // The minimum strength of a TaskForce asks for the unit's full combat power; only the target's strength counts its damage.
        if (!join(type, facts.cost, to_single(info->combat_power)) && hero_attachment && (facts.hero || scripted_heroes.contains(type))) {
            ++slots[allocations[chosen]].count; // an attached hero counts in its team, not in the force totals
            fill(allocations[chosen]);
            changed |= !plan.taskforces[slot.force].teams[slot.team].percentage_based;
        }
        for (const auto& spawned : facts.garrisons) {
            if (const auto* brought = host_->type(spawned.type)) force_categories[slot.force] |= brought->category_bits;
            join(spawned.type, spawned.cost, spawned.power);
        }
        // WGA-443: the chosen type stays a candidate, also when it fills no team. As in the original only a refusal ends the
        // selection; for such a unit that is the money, whose income counts no further than the goal's time limit.
        if (objects[chosen]) used.insert(objects[chosen]);
        else if (!plan.magic) { potential.cost = to_single(potential.cost + facts.cost); remaining = to_single(remaining - facts.population); }
        if (!objects[chosen] && facts.structure) {
            ++selected_structures[type];
            --structure_slots[static_cast<std::size_t>(facts.channel)];
        }
        if (production_fold.feasible()) {
            current_seconds = production_fold.seconds();
            if (Real{} < current_seconds) current_budget = resources(current_seconds);
        }
        if (contrast_rows[chosen] < input->contrast.size()) {
            const auto row = contrast_rows[chosen];
            const auto applied = input->contrast[row].category == 0 ? power
                : input->unscaled_domain_totals
                    ? to_single(power * to_single(to_single(contrast_factor(*info, input->contrast[row].category))
                        * (input->contrast[row].channel == gc::ProductionDomain::ground ? to_single(facts.terrain_effectiveness) : real(1))))
                    : to_single(to_single(power * contrast_factor(*info, input->contrast[row].category))
                        * (facts.channel == gc::ProductionDomain::ground ? facts.terrain_effectiveness : real(1)));
            const auto residual = potential.current_contrast[row].force - applied;
            potential.current_contrast[row].force = input->unscaled_domain_totals ? residual : to_single(residual);
            if (input->contrast[row].category != 0) for (std::size_t total = 0; total < input->contrast.size(); ++total)
                if (!input->contrast[total].category && input->contrast[total].channel == facts.channel
                    && input->contrast[total].escort == input->contrast[row].escort)
                    potential.current_contrast[total].force = input->unscaled_domain_totals
                        ? potential.current_contrast[total].force - power : to_single(potential.current_contrast[total].force - power);
        } else if (input->unscaled_domain_totals) {
            for (std::size_t row = 0; row < input->contrast.size(); ++row)
                if (!input->contrast[row].category && !input->contrast[row].escort
                    && input->contrast[row].channel == facts.contrast_fallback_channel.value_or(facts.channel)) {
                    potential.current_contrast[row].force -= power; break;
                }
        }
        for (std::size_t garrison = 0; garrison < facts.garrisons.size(); ++garrison) {
            const auto& spawned = facts.garrisons[garrison]; const auto* spawned_type = host_->type(spawned.type);
            const auto row = garrison_rows[chosen][garrison];
            if (row >= input->contrast.size()) {
                if (spawned.all_main_domains) for (std::size_t total = 0; total < input->contrast.size(); ++total)
                    if (!input->contrast[total].category && !input->contrast[total].escort && input->contrast[total].channel == spawned.channel) {
                        potential.current_contrast[total].force -= spawned.power; break;
                    }
                continue;
            }
            const auto applied = !input->contrast[row].category ? spawned.power
                : spawned.all_main_domains
                    ? to_single(spawned.power * to_single(to_single(contrast_factor(*spawned_type, input->contrast[row].category))
                        * (input->contrast[row].channel == gc::ProductionDomain::ground ? to_single(spawned.terrain_effectiveness) : real(1))))
                    : to_single(to_single(spawned.power * contrast_factor(*spawned_type, input->contrast[row].category))
                        * (spawned.channel == gc::ProductionDomain::ground ? spawned.terrain_effectiveness : real(1)));
            const auto residual = potential.current_contrast[row].force - applied;
            potential.current_contrast[row].force = spawned.all_main_domains ? residual : to_single(residual);
            if (input->contrast[row].category) for (std::size_t total = 0; total < input->contrast.size(); ++total)
                if (!input->contrast[total].category && !input->contrast[total].escort
                    && input->contrast[total].channel == (spawned.all_main_domains ? input->contrast[row].channel : spawned.channel))
                    potential.current_contrast[total].force = spawned.all_main_domains
                        ? potential.current_contrast[total].force - spawned.power : to_single(potential.current_contrast[total].force - spawned.power);
        }
        changed |= force_categories[slot.force] != categories_before;
        for (std::size_t row = 0; row < contrast_before.size(); ++row)
            changed |= Real{} < contrast_before[row].force && potential.current_contrast[row].force < contrast_before[row].force;
        if (!changed && !longest_build) {
            longest_build = Real{};
            for (const auto& row : input->producers) longest_build = std::max(*longest_build, numeric::from_fixed(row.build_seconds));
        }
        const bool jumped = !changed && to_single(real(2) * *longest_build) < to_single(current_seconds - seconds_before);
        if (hang_guard.endless(changed, jumped, to_single(current_budget - potential.cost))) {
            endless_selections_.note(plan.name);
            clear_roster(); // the original never gets a plan out of this selection, so there is none to stand
            // A run that drew at random is not remembered: another run could end differently and would move the stream.
            if (stream(player).seed() == stream_before) {
                if (remembered.size() == GalacticStoppedSelection::remembered) remembered.erase(remembered.begin());
                remembered.emplace_back(stopped_key, std::make_shared<const GalacticStoppedSelection>(
                    GalacticStoppedSelection{*input, loop_reads(), potential.current_contrast}));
            }
            return false;
        }
    }
    potential.valid = !needs() && (plan.ignore_target || !deficits())
        && (!(Real{} < input->maximum_cost) || !(input->maximum_cost < current_cost))
        && (!potential.units.empty() || std::any_of(plan.taskforces.begin(), plan.taskforces.end(), [](const auto& force) { return force.required; }));
    return potential.valid;
}

Engine::GalacticPlanShips Engine::galactic_plan_ships(const PlayerAi& player, const Plan& running, tactical::TypeId type) const {
    GalacticPlanShips out;
    const auto goal = std::find_if(player.active.begin(), player.active.end(), [&](const Goal& row) { return row.id == running.goal; });
    if (goal == player.active.end() || !goal->potential) return out;
    const auto& potential = *goal->potential;
    const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host_->galactic_execution.get());
    const auto* store = actions && actions->qualified_freestore_available() ? &actions->qualified_freestore() : nullptr;
    const auto* held = store ? store->reservations(player.player) : nullptr;
    std::set<sim::EntityId> given, present;
    for (const auto& task : player.tasks) {
        const auto* force = taskforce(task.taskforce);
        if (force && force->plan == running.id && task.type == type && task.source == 0 && task.object) given.insert(task.object);
    }
    out.given = given.size();
    for (std::size_t unit = 0; unit < potential.units.size(); ++unit) {
        const auto ship = potential.freestore[unit];
        if (potential.sources[unit] != 0 || potential.units[unit] != type || !ship || given.contains(ship) || player.assigned.contains(ship)) continue;
        // A lost ship, or one with a new owner, has left the free store.
        const auto* actor = store ? nullptr : host_->view->find(ship);
        if (store ? !store->contains(player.player, ship) : !actor || actor->owner != player.player) { ++out.gone; continue; }
        // WGA-164: only the plan's own reservation gives out a ship. One whose reservation was released is not lost.
        if (store) if (const auto row = held->find(ship); row == held->end() || row->second != potential.id) continue;
        present.insert(ship);
    }
    out.present = present.size();
    const auto other = [&](sim::EntityId object, tactical::TypeId row) {
        out.others += row == type && !present.contains(object) && !player.assigned.contains(object);
    };
    if (store) for (const auto& [object, facts] : store->inventory()) { if (store->contains(player.player, object)) other(object, facts.object.type); }
    else for (const auto& row : galactic_freestore(player, *goal, plans_[running.definition])) other(row.object, row.type);
    return out;
}

// WGA-341/342: a request registers with every ship of its type in the free store, also a planned purchase, unless its plan turns the
// free store off or makes its ships directly. The saved source and token hold what it counted.
void Engine::register_galactic_request(PlayerAi& player, const Plan& running, BuildTask& task) {
    const auto unit = SharedShip::bought_unit(task.pool_token);
    // WGA-345: the proposal holds the price of one ship. The first request for a shared one uses it; each later one still has to get
    // its own (give_extra_price), and so does one whose ship was lost.
    task.allocated = !unit || std::none_of(player.tasks.begin(), player.tasks.end(), [&](const BuildTask& earlier) {
        const auto* force = taskforce(earlier.taskforce);
        return SharedShip::bought_unit(earlier.pool_token) == unit && force && force->plan == running.id;
    });
    const auto& definition = plans_[running.definition];
    if (task.source != 0 && (task.source != 2 || !definition.allow_free_store || definition.magic)) return;
    const auto ships = galactic_plan_ships(player, running, task.type);
    const auto there = ships.present + ships.others;
    if (task.source == 0) {
        if (!there && ships.gone) { task.source = 2; task.pool_token = SharedShip::lost; task.allocated = false; }
        else if (there || ships.given) task.pool_token = SharedShip::chances({ships.present, ships.others});
        return;
    }
    if (!there) return;
    if (task.allocated) {
        // The proposal's price stays with the goal, not given out, until the count is zero.
        auto* funding = dynamic_cast<GalacticFunding*>(player.galactic_funding.get());
        const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host_->galactic_execution.get());
        if (!funding || !actions) return;
        required(funding->withhold_resources(player.player, running.goal, required(actions->generic_build_cost(task.type))));
        task.allocated = false;
    }
    task.source = 0;
    task.pool_token = SharedShip::chances({ships.present, ships.others, true, unit ? (unit - 1) / 2 + 1 : 0});
}

void Engine::service_galactic_execution(PlayerAi& player) {
    const SelectionOrigin origin(2);
    ExecutionFacts facts(this, player.player);
    auto taskforces_ = all_taskforces();
    auto blocks_ = all_blocks();
    const auto native_record_write = native_record_scope();
    native_records_changed(player.player, {4, 13, 14, 15, 16, 17, 21, 22, 23, 32});
    mark_native_state_changed();
    std::map<std::uint64_t, std::vector<std::size_t>> touched;
    std::size_t task_index{};
    const auto begin_assembly = [&](BuildTask& task, galactic_ai::NativeActions& actions) {
        task.failed = false;
        // WGA-160: a produced unit retained for assembly leaves the free store whatever its reservation or movement says, or
        // the automatic landing of free-store units (WGA-416) lands it again. A free-store task left it when it was assigned.
        if (task.source == 2 && actions.qualified_freestore_available())
            actions.qualified_freestore().remove_membership(player.player, task.object);
        if (!task.synchronized_staging) {
            const auto prepared = required(actions.prepare_assembly_actor(player.player, task.object));
            task.failed = !prepared.admitted;
            auto& force = taskforces_.at(task.taskforce);
            if (prepared.admitted && (force.units.empty() || !force.galactic_fleet)) force.galactic_fleet = prepared.request;
        }
        task.finished = task.failed;
        task.galactic_assembly = task.failed ? BuildTask::GalacticAssembly::failed
            : task.synchronized_staging ? BuildTask::GalacticAssembly::waiting : BuildTask::GalacticAssembly::assigned;
        // Reserve the association while synchronized actors await departure.
        if (!task.failed) player.assigned[task.object] = task.taskforce;
        task.state_entered = static_cast<std::uint64_t>(frame_);
        mark_native_state_changed();
        mark_galactic_tasks_changed();
        if (task.failed) {
            return_unjoined_actor(player, task);
            signal_production_failed(player, task);
        }
    };
    // WGA-351: every purchase that fails on its own tells its TaskForce here, at once.
    const auto fail = [&](BuildTask& task) {
        task.finished = task.failed = true;
        mark_galactic_tasks_changed();
        signal_production_failed(player, task);
    };
    // A finished structure or base: it stands on its planet, in no fleet and on no surface.
    const auto stands_on_planet = [](const galactic_ai::NativeActions& actions, sim::EntityId object) {
        const auto snapshot = actions.snapshot();
        return snapshot->production() && std::any_of(snapshot->production()->planets.begin(), snapshot->production()->planets.end(),
            [&](const auto& planet) { return std::any_of(planet.objects.begin(), planet.objects.end(), [&](const auto& row) { return row.id == object; }); });
    };
    // Another open request of the plan for this type has one chance less once a ship was given out (WGA-341).
    const auto take_chances = [&](const BuildTask& task, const Plan& running) {
        for (auto& other : player.tasks) {
            if (&other == &task || other.type != task.type || other.source != 0 || other.finished || other.object
                || !SharedShip::has_chances(other.pool_token)) continue;
            auto count = SharedShip::count(other.pool_token);
            const auto* force = taskforce(other.taskforce);
            if (!count.held || !force || force->plan != running.id) continue;
            --count.held; other.pool_token = SharedShip::chances(count);
        }
    };
    // Whether a look that found no ship goes on to buy one: the other requests of its plan got every ship that was there when it was
    // registered. A ship that was lost since is no reason: the request waits.
    const auto lost_race = [&](const BuildTask& task, const Plan& running) {
        if (SharedShip::has_chances(task.pool_token)) return SharedShip::count(task.pool_token).held == 0;
        // A task of a save made before the chances: as many looks buy as there are beyond the ships, once one ship was given out.
        const auto extra = SharedShip::extra_looks(task.pool_token);
        if (!extra) return false;
        std::uint64_t bought{}; bool given{};
        for (const auto& other : player.tasks) {
            const auto* force = &other == &task ? nullptr : taskforce(other.taskforce);
            if (!force || force->plan != running.id || other.type != task.type) continue;
            if (other.source == 2) bought += other.pool_token == task.pool_token || other.pool_token == SharedShip::lost;
            else if (other.object) given = true;
        }
        return given && bought < extra;
    };
    // Such a look was chosen without a producer. The planet queues find one (WGA-521..524); without them the best one is looked for when
    // the order is placed, as in a selection.
    const auto find_producer = [&](const BuildTask& task, const Plan& running) -> sim::EntityId {
        const auto* goal = find_goal(player, running.goal);
        if (!goal) return 0;
        const auto input = galactic_selection(player, *goal, plans_[running.definition]);
        if (!input) return 0;
        const auto type = input->types.find(task.type);
        if (type == input->types.end()) return 0;
        if (type->second.structure || type->second.base) return running.target_object;
        const gg::ProducerIndex producers(input->producers, player.player);
        gg::ProductionRequest request; request.type = task.type; request.channel = type->second.channel;
        const auto probe = required(gg::ProductionFold(producers).probe(request, executor(perception_executor_)));
        return probe.feasible ? probe.producer : 0;
    };
    // The count is zero: the request becomes a purchase and its price is given out now, once. The planet queues find its planet
    // (WGA-521..524); without them one that waited takes the producer that is best now.
    const bool queues = galactic_build_sites_ && dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get())
        && dynamic_cast<GalacticFunding*>(player.galactic_funding.get());
    const auto to_purchase = [&](BuildTask& task, const Plan& running, bool waited) {
        if (SharedShip::has_chances(task.pool_token)) {
            const auto count = SharedShip::count(task.pool_token);
            if (!count.planned) task.pool_token = SharedShip::lost;
            else {
                task.pool_token = SharedShip::bought_unit(task.pool_token);
                if (waited && !queues) if (const auto producer = find_producer(task, running)) task.producer = producer;
            }
        }
        task.source = 2; task.allocated = false; task.state_entered = static_cast<std::uint64_t>(frame_);
        give_extra_price(player, task, running);
    };
    // WGA-164: ships that the plan does not hold refuse a new request, each once. One that was lost before it could do that stays in the
    // count. This comes before any ship is given out, so that another plan's ship is not taken for a lost one.
    for (auto& task : player.tasks) {
        auto count = SharedShip::count(task.pool_token);
        if (task.finished || task.source != 0 || task.object || !count.others) continue;
        const auto* force = taskforce(task.taskforce);
        const auto* running = force ? plan(force->plan) : nullptr;
        const auto* goal = running ? find_goal(player, running->goal) : nullptr;
        if (!goal || !goal->potential) continue;
        count.held += count.others - std::min(count.others, galactic_plan_ships(player, *running, task.type).others);
        count.others = 0;
        task.pool_token = SharedShip::chances(count);
        if (!count.held) to_purchase(task, *running, false);
    }
    // After the refusals: a request that they brought to zero is on the queues' waiting list in this same service (WGA-521).
    const auto waiting = service_galactic_build_queues(player);
    for (auto& task : player.tasks) {
        const auto index = task_index++;
        touched[task.block].push_back(index);
        ++facts.work.indexed_tasks;
        if (task.finished || waiting.contains(index)) continue;
        // Native purchases and other task kinds may publish changed production
        // facts. Their ordered admission must precede the next preparation.
        if (task.source != 0) facts.stages.clear();
        auto force = taskforces_.find(task.taskforce);
        const auto* running = force == taskforces_.end() ? nullptr : this->plan(force->second.plan);
        if (!running || !galactic_goal(player.player, running->goal)) {
            // Assembly has a registered request/phase to terminate as well.
            if (task.galactic_assembly == BuildTask::GalacticAssembly::none) task.finished = task.failed = true;
            continue;
        }
        if (task.source == 2) {
            if (task.galactic_assembly != BuildTask::GalacticAssembly::none) continue;
            if (task.completion == 0) {
                give_extra_price(player, task, *running);
                const bool lost_look = SharedShip::extra_looks(task.pool_token) != 0 || task.pool_token == SharedShip::lost;
                const auto producer = lost_look ? find_producer(task, *running) : task.producer ? task.producer : running->target_object;
                if (!start_galactic_build(player, task, *running, producer)) { fail(task); continue; }
            }
            if (plans_[running->definition].magic) {
                task.object = task.completion; task.finished = true;
            } else {
                const auto status = required(galactic_build_observer_(player.player, task.completion));
                if (status.state == GalacticBuildStatus::State::waiting) continue;
                task.finished = true;
                task.state_entered = static_cast<std::uint64_t>(frame_);
                mark_galactic_tasks_changed();
                task.failed = status.state == GalacticBuildStatus::State::failed;
                task.object = status.object;
                if (!task.failed && task.object) if (const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host_->galactic_execution.get())) {
                    task.object = required(actions->build_actor(player.player, task.completion));
                    if (!task.staging || force->second.units.empty())
                        if (const auto fleet = actions->containing_fleet(player.player, task.object)) force->second.galactic_fleet = *fleet;
                }
                // WGA-160: with a staging planet an ordinary mobile result is retained for assembly (WGA-485). A tech,
                // structure or base result has no fleet or surface place and finishes here.
                if (!task.failed && task.object && task.staging) {
                    auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
                    if (actions && actions->assembly_location(player.player, task.object)) begin_assembly(task, *actions);
                    else if (actions && !stands_on_planet(*actions, task.object)) task.failed = true; // the built unit is gone already
                }
                if (task.failed && task.galactic_assembly == BuildTask::GalacticAssembly::none) signal_production_failed(player, task);
            }
        } else if (task.source == 0) {
            if (task.galactic_assembly != BuildTask::GalacticAssembly::none) continue;
            const auto* goal = find_goal(player, running->goal);
            if (!goal) throw std::runtime_error("galactic assignment facts unavailable");
            auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
            // WGA-164: only the reservation, the planet and whether the ship is under way decide. So the ships come from the store's
            // own reservations: a blocked route, a planet that the AI may not use or a late view must not hide one, as they do when a
            // plan is made. A ship without the plan's reservation refuses the request, also one of the plan that was lost and came back.
            const auto* store = actions && actions->qualified_freestore_available() && goal->potential ? &actions->qualified_freestore() : nullptr;
            const auto* held = store ? store->reservations(player.player) : nullptr;
            std::vector<GalacticSelectionObject> rows;
            if (held) {
                for (const auto& [object, reserved_by] : *held) {
                    const auto* ship = reserved_by == goal->potential->id ? store->facts(object) : nullptr;
                    if (ship) rows.push_back({object, {}, false, ship->object.type, ship->object.transit});
                }
            } else rows = galactic_freestore(player, *goal, plans_[running->definition]); // only the free store of the input (#7056)
            sim::EntityId fallback{};
            sim::EntityId waiting_ship{};
            for (const auto& row : rows) {
                if (row.type != task.type || player.assigned.contains(row.object)) continue; // WGA-312
                const auto reservation = player.reserved.find(row.object);
                const bool own = held || (reservation != player.reserved.end() && reservation->second == running->goal);
                const auto* unit = host_->view->find(row.object);
                // WGA-164/307: a ship under way is waited for, and so is one that the AI does not see yet as its own.
                if (row.in_transit || !unit || unit->owner != player.player) {
                    if (!waiting_ship && own && (row.in_transit || !unit || held)) waiting_ship = row.object;
                    continue;
                }
                if (own) { task.object = row.object; break; }
                if (!fallback && reservation == player.reserved.end()) fallback = row.object;
            }
            // WGA-164/305/307: a refused unreserved association cannot exhaust
            // this task while its reserved actor awaits transit or view publication.
            // WGA-161 applies from the first update, before a transit wait.
            const auto wait_for = [&](sim::EntityId ship) {
                task.object = 0;
                if (!actions || plans_[running->definition].magic || galactic_free_ship_has_room(*actions, player, task)) return;
                take_chances(task, *running);
                release_claim(player, running->goal, ship);
                return_galactic_actor(force->second, ship);
                fail(task);
            };
            if (!task.object && waiting_ship) { wait_for(waiting_ship); continue; }
            if (!task.object) task.object = fallback;
            if (task.object && actions && actions->qualified_freestore_available()) {
                const auto assigned = actions->qualified_freestore().assign(player.player, task.object, goal && goal->potential ? goal->potential->id : 0);
                if (assigned == galactic_ai::FreestoreAssignment::waiting) { wait_for(task.object); continue; }
                if (assigned == galactic_ai::FreestoreAssignment::failed) task.object = 0;
            }
            if (!task.object) {
                // WGA-341: a request with chances left stays open: it buys nothing, takes no money and does not fail. It ends with its
                // plan. That holds also when its lost ship came back without the reservation (WGA-164). A request without a count waits
                // only while a ship of its plan is lost.
                const bool counted = SharedShip::has_chances(task.pool_token);
                if (!lost_race(task, *running) && (counted || galactic_plan_ships(player, *running, task.type).gone)) continue;
                // WGA-164/341: every ship went to another request or refused this one. The look ends here without a failure; from the
                // next service on it waits for a planet like any purchase.
                if (!counted && !SharedShip::extra_looks(task.pool_token)) task.pool_token = SharedShip::lost;
                to_purchase(task, *running, true);
                continue;
            }
            if (goal->potential && std::find(goal->potential->freestore.begin(), goal->potential->freestore.end(), task.object)
                    != goal->potential->freestore.end()) take_chances(task, *running);
            if (actions && !plans_[running->definition].magic && !galactic_free_ship_has_room(*actions, player, task)) {
                return_unjoined_actor(player, task);
                task.object = 0;
                fail(task);
                continue;
            }
            task.finished = true; task.failed = false;
            if (task.staging) {
                if (!actions) throw std::runtime_error("staged freestore assignment requires its native assembly owner");
                begin_assembly(task, *actions);
            }
        } else fail(task);
        if ((task.finished || task.galactic_assembly == BuildTask::GalacticAssembly::assigned) && !task.failed && task.object) {
            if (player.assigned.contains(task.object) && player.assigned.at(task.object) != task.taskforce)
                throw std::runtime_error("galactic completion object belongs to another taskforce");
            join_force(force->second, task.object);
            force->second.had_units = true;
            player.assigned[task.object] = task.taskforce;
            task.joined = true;
        }
    }
    service_galactic_assembly(player);
    for (const auto& [id, tasks] : touched) {
        const auto block = blocks_.find(id); if (block == blocks_.end()) continue;
        bool done = true;
        for (const auto index : tasks) {
            const auto& task = player.tasks[index];
            ++facts.work.reduced_tasks;
            done = done && task.finished;
        }
        if (done) {
            // Failure notices carry the outcome. The block reports completion only.
            block->second.finished = block->second.result = true;
        }
    }
}

core::Result<std::pair<Real, bool>> Engine::galactic_freestore_selection_facts(
    tactical::PlayerId id, gc::PlanetId target_id, sim::EntityId object, const PlanDef& definition) const {
    return galactic_freestore_selection_batch(id, target_id, definition)(object);
}

Engine::GalacticFreestoreActorFacts Engine::galactic_freestore_selection_batch(
    tactical::PlayerId id, gc::PlanetId target_id, const PlanDef& definition) const {
    using Result = core::Result<std::pair<Real, bool>>;
    // Everything here depends on (player, target, plan, completed publication), never on the actor. Each piece is
    // resolved lazily at the position the per-actor read first needed it, so the first refusal and its order are
    // exactly those of an independent read of that actor.
    struct Batch {
        const galactic_ai::NativeActions* actions{};
        const GalacticWorld* world{};
        const PlayerAi* player{};
        std::shared_ptr<galactic_ai::QualifiedFreestore> store;
        bool snapshot_read{};
        std::shared_ptr<const gc::GalacticSnapshot> snapshot;
        bool goals_scanned{}, ambiguous{};
        const GoalType* goal_type{};
        bool stage_ready{};
        std::optional<core::Diagnostic> stage_failure;
        ExecutionFacts* memo{};
        std::shared_ptr<const galactic_ai::WorldInput> input;
        std::shared_ptr<const std::vector<gc::PlanetId>> stages;
        std::vector<const galactic_ai::TargetInput*> positions; // one per stage; null when the stage has no target row
        bool prefix{};
        Real tolerance{};
    };
    auto batch = std::make_shared<Batch>();
    batch->actions = dynamic_cast<const galactic_ai::NativeActions*>(host_->galactic_execution.get());
    batch->world = dynamic_cast<const GalacticWorld*>(host_->ai_world.get());
    batch->player = player_ai(id);
    return [this, batch, id, target_id, &definition](sim::EntityId object) -> Result {
        const auto refuse = [](std::string message) { return Result::failure(detail::make_error(authoritative::codes::missing_api, std::move(message))); };
        auto& b = *batch;
        const auto* world = b.world;
        if (!b.actions || !world || !b.player || !b.player->galactic) return refuse("BTP-U04: native stage/garrison owners unavailable");
        if (!b.store) b.store = b.actions->freestore_owner().lock();
        const auto* facts = b.store ? b.store->facts(object) : nullptr;
        if (!facts || !facts->qualified || facts->object.owner != id || !galactic_stage_garrison_)
            return refuse("BTP-U04: retained per-object garrison flag unavailable");
        if (!b.snapshot_read) { b.snapshot = b.actions->snapshot(); b.snapshot_read = true; }
        const auto& snapshot = b.snapshot; if (!snapshot) return refuse("BTP-U04: completed stage world unavailable");
        const auto garrison = galactic_stage_garrison_(id, *snapshot, object);
        if (!garrison) return Result::failure(garrison.error());
        if (!target_id) return Result::success({Real{}, garrison.value()}); // BTP-S01: global proposal has zero stage cost
        if (!galactic_stage_combat_skip_) return refuse("BTP-U04: retained actor combat-skip predicate unavailable");
        const auto skip = galactic_stage_combat_skip_(id, *snapshot, object);
        if (!skip) return Result::failure(skip.error());
        if (skip.value()) return Result::success({Real{}, garrison.value()});
        if (!b.goals_scanned) {
            b.goals_scanned = true;
            for (const auto* rows : {&b.player->active, &b.player->proposed}) for (const auto& goal : *rows) {
                const auto* destination = target(goal.target);
                const auto* running = plan(goal.plan);
                const auto index = goal.potential ? std::optional{goal.potential->plan}
                    : running ? std::optional{running->definition} : std::nullopt;
                if (!destination || destination->object != target_id || !index || plans_.at(*index).name != definition.name) continue;
                const auto* candidate = b.player->functions.at(goal.function).goal;
                if (b.goal_type && b.goal_type->reachability != candidate->reachability) { b.ambiguous = true; break; }
                b.goal_type = candidate;
            }
        }
        if (b.ambiguous) return refuse("BTP-U04: ambiguous authored staging policy");
        if (!b.goal_type || !galactic_stage_catalog_) return refuse("BTP-U04: retained goal/stage catalog unavailable");
        const auto* goal_type = b.goal_type;
        if (!b.stage_ready) {
            b.stage_ready = true;
            const auto constraints = galactic_stage_catalog_->constraints.find(definition.name);
            b.input = world->copy_input();
            if (constraints == galactic_stage_catalog_->constraints.end() || !b.input || !snapshot || !host_->view) {
                b.stage_failure = detail::make_error(authoritative::codes::missing_api, "BTP-U04: authored stage constraints/completed world unavailable");
            } else {
                const auto& input = b.input;
                auto* memo = execution_facts;
                if (memo && (memo->engine != this || memo->player != id)) memo = nullptr;
                b.memo = memo;
                if (memo) memo->publication(snapshot, input);
                const StageKey key{&definition, target_id, goal_type->reachability};
                if (memo) {
                    const auto cached = memo->stages.find(key);
                    if (cached != memo->stages.end()) { b.stages = cached->second; ++memo->work.stage_reuses; }
                }
                if (!b.stages) {
                    if (memo) ++memo->work.stage_preparations;
                    std::vector<gc::PlanetId> sites;
                    if (target_id && upper_case(goal_type->reachability) != "SINGLE_HOP_DISCONNECTED") {
                        auto listed = world->goal_sites(id, target_id, goal_type->reachability);
                        if (!listed) b.stage_failure = detail::make_error(authoritative::codes::missing_api, "BTP-U04: stage production-site relation unavailable");
                        else sites = std::move(*listed);
                        if (memo) memo->work.production_sites += sites.size();
                    }
                    if (!b.stage_failure) {
                        auto computed = galactic_force_stages(definition, constraints->second.forces, target_id, goal_type->reachability, sites);
                        if (!computed) b.stage_failure = computed.error();
                        else {
                            b.stages = std::make_shared<const std::vector<gc::PlanetId>>(std::move(computed).value());
                            if (memo) memo->stages.emplace(key, b.stages);
                        }
                    }
                }
                if (!b.stage_failure) {
                    b.positions.reserve(b.stages->size());
                    for (const auto stage : *b.stages) {
                        const auto position = std::find_if(input->targets.begin(), input->targets.end(), [&](const auto& row) { return row.planet == stage; });
                        b.positions.push_back(position == input->targets.end() ? nullptr : &*position);
                    }
                    b.prefix = upper_case(goal_type->reachability) == "SINGLE_HOP_DISCONNECTED";
                    b.tolerance = parse_real("0.0001").value();
                }
            }
        } else if (b.memo && !b.stage_failure) ++b.memo->work.stage_reuses; // the same retained stage list, read for this actor
        if (b.stage_failure) return Result::failure(*b.stage_failure);
        const auto& stages = b.stages;
        const auto* actor = host_->view->find(object);
        // A free-store actor the AI's roster does not show (or shows under another owner) cannot be staged: it is rejected
        // for this proposal (BTP-S02), the same as an unreachable one, never a fault that stops the player's AI.
        if (!actor || actor->owner != id) return Result::success({gg::rejected_estimate(), garrison.value()});
        auto source = facts->object.planet;
        if (!source && facts->parent && facts->enroute) {
            const auto fleet = std::lower_bound(snapshot->fleets().begin(), snapshot->fleets().end(), facts->parent,
                [](const auto& row, auto key) { return row.id < key; });
            if (fleet != snapshot->fleets().end() && fleet->id == facts->parent && fleet->motion.transit) {
                const auto& transit = *fleet->motion.transit;
                if (transit.hop + 1 < transit.path.size()) source = transit.path[transit.hop + 1];
            }
        }
        if (!source) return Result::success({gg::rejected_estimate(), garrison.value()});
        if (!galactic_stage_usability_) return refuse("BTP-U04: source planet AI-usability unavailable");
        const auto usable = galactic_stage_usability_(id, *snapshot, source);
        if (!usable) return Result::failure(usable.error());
        if (!usable.value()) return Result::success({gg::rejected_estimate(), garrison.value()});
        if (!world->execution_available()) return refuse("BTP-U04: stage reach helper/pathfinder unavailable");
        Real cost{}; bool reachable{};
        for (std::size_t index = 0; index < stages->size(); ++index) {
            const auto stage = (*stages)[index]; const auto* position = b.positions[index];
            if (!position) return refuse("BTP-U04: stage target position unavailable");
            Real helper = gg::rejected_estimate();
            if (source == stage) helper = {};
            else if (const auto* route = world->execution_route(id, source, stage)) {
                if (!route->empty && (b.prefix ? route->prefix_threat : route->threat) <= b.tolerance) helper = route->distance;
            }
            if (helper != gg::rejected_estimate()) { cost = to_single(cost + to_single(helper * helper)); reachable = true; }
            const auto x = to_single(numeric::from_fixed(actor->position.x) - numeric::from_fixed(position->position.x));
            const auto y = to_single(numeric::from_fixed(actor->position.y) - numeric::from_fixed(position->position.y));
            cost = to_single(cost + to_single(to_single(x * x) + to_single(y * y)));
        }
        if (!reachable || stages->empty()) return Result::success({gg::rejected_estimate(), garrison.value()});
        return Result::success({to_single(cost / real(stages->size())), garrison.value()}); // BTP-S02/03
    };
}

core::Result<Engine::GalacticBuildPublication> Engine::galactic_build_budgets(
    const galactic_ai::NativeActions& actions, const GalacticFunding& funding) const {
    using Result = core::Result<GalacticBuildPublication>;
    const auto funding_revision = funding.state_revision(); const auto actions_revision = actions.build_state_revision();
    // S9a: inside a player turn the revision stacks the committed counter and the staged changes of every
    // turn so far (the pass is still sequential), and the memo is the turn's own.
    const auto reader = build_budget_reader();
    auto* turn = staged();
    const std::uint64_t task_revision = galactic_build_tasks_revision();
    const std::array key{task_revision, funding_revision, actions_revision};
    auto& memo = turn ? turn->build_cache : galactic_build_cache_;
    auto& memo_key = turn ? turn->build_cache_key : galactic_build_cache_key_;
    // Foreign-player evaluations keep using the calling turn's scratch. A player need not own a native
    // AI state to evaluate equations, and a query must never write another player's effects.
    if (memo && memo_key == key && (turn ? turn->build_cache_reader : galactic_build_cache_reader_) == reader) return Result::success(memo);
    std::vector<GalacticBudgetBuild> rows;
    std::set<sim::EntityId> associated;
    for (const auto& player : players_) {
        if (!player.galactic) return Result::failure(detail::make_error(authoritative::codes::invalid_request, "build publication requires a galactic owner"));
        const auto ledger = funding.state().find(player.player);
        for (const auto& task : player.tasks) {
            if (task.source != 2 || !task.completion || !task.associated_producer) continue;
            const auto purchase = actions.purchases().find(task.completion);
            const auto* force = taskforce(task.taskforce); const auto* owner = force ? plan(force->plan) : nullptr;
            if (purchase == actions.purchases().end() || !owner || owner->player != player.player
                || purchase->second.player != owner->player || purchase->second.goal != owner->goal
                || purchase->second.requested_type != task.type || purchase->second.producer != task.associated_producer)
                return Result::failure(detail::make_error(authoritative::codes::invalid_request, "build publication task/plan/producer association disagrees"));
            const auto head = actions.build_head(player.player, task.completion);
            if (!head) return Result::failure(head.error());
            if (!head.value().entry || head.value().entry->build_id != task.completion) continue;
            if (!associated.insert(task.completion).second) return Result::failure(detail::make_error(authoritative::codes::invalid_request, "build publication duplicates an actual head"));
            GalacticBudgetBuild row; row.planet = task.associated_producer; row.type = task.type;
            row.builder = player.player; row.channel = head.value().channel; row.build = task.completion;
            row.status = task.finished ? (task.salvage ? GalacticBudgetBuild::Status::salvage : GalacticBudgetBuild::Status::finished)
                : GalacticBudgetBuild::Status::goal;
            if (!task.finished) {
                if (ledger == funding.state().end() || !ledger->second.goals.contains(owner->goal))
                    return Result::failure(detail::make_error(authoritative::codes::invalid_request, "unfinished build publication requires its live goal budget"));
                const auto& goal = ledger->second.goals.at(owner->goal);
                const auto held = math::add(goal.capital, goal.accumulated);
                if (!held) return Result::failure(held.error());
                row.cost_to_completion = numeric::from_fixed(goal.cost);
                row.spendable = numeric::from_fixed(std::min(held.value(), goal.cost));
                row.budget_seconds = numeric::from_fixed(std::max(goal.remaining, math::Fixed{}));
            }
            // Slice 1 keeps every association check at its original read point. Only the immutable consumer
            // publication is projected; the shared producer read waits for the barrier-start freeze.
            if (!reader || player.player == reader) rows.push_back(row);
        }
    }
    memo = std::make_shared<const std::vector<GalacticBudgetBuild>>(std::move(rows));
    memo_key = key;
    if (turn) turn->build_cache_reader = reader;
    else galactic_build_cache_reader_ = reader;
    return Result::success(memo);
}

core::Result<math::Fixed> Engine::galactic_build_remaining_cost(tactical::PlayerId id, const BuildTask& task) const {
    using Result = core::Result<math::Fixed>;
    const auto* force = taskforce(task.taskforce); const auto* owner = force ? plan(force->plan) : nullptr;
    if (!owner || owner->player != id) return Result::failure(detail::make_error(authoritative::codes::invalid_request, "remaining cost requires its owning TaskForce/plan/player"));
    if (task.object) return Result::success({});
    const auto* actions = dynamic_cast<const galactic_ai::NativeActions*>(host_->galactic_execution.get());
    if (!actions) return Result::failure(detail::make_error(authoritative::codes::missing_api, "remaining cost requires the production owner"));
    if (!task.associated_producer) return actions->generic_build_cost(task.type);
    return actions->build_remaining_cost(id, task.completion);
}

void Engine::salvage_galactic_goal(PlayerAi& player, std::uint64_t goal_id) {
    const auto native_record_write = native_record_scope();
    native_records_changed(player.player, {4, 13, 14, 15, 16, 17});
    auto* funding = dynamic_cast<GalacticFunding*>(player.galactic_funding.get());
    auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
    if (!funding) throw std::runtime_error("goal salvage requires the retained funding owner");
    const auto ledger = funding->state().find(player.player);
    if (ledger == funding->state().end() || !ledger->second.goals.contains(goal_id)) return;
    const auto& goal = ledger->second.goals.at(goal_id);
    const auto pool = required(math::add(goal.capital, goal.accumulated));
    std::vector<BuildTask*> candidates;
    for (auto& task : player.tasks) {
        const auto* force = taskforce(task.taskforce); const auto* owner = force ? plan(force->plan) : nullptr;
        if (!owner || owner->goal != goal_id || task.source != 2 || !task.completion || !task.associated_producer) continue;
        // The production owner is only needed once a task has a purchase to salvage.
        if (!actions) throw std::runtime_error("goal salvage requires the retained production owner");
        const auto purchase = actions->purchases().find(task.completion);
        if (purchase == actions->purchases().end()) throw std::runtime_error("salvage task association is unavailable");
        const auto head = required(actions->build_head(player.player, task.completion));
        if (!head.entry || !head.entry->pay_as_you_go) continue;
        const auto cost = required(actions->build_remaining_cost(player.player, task.completion));
        if (cost.raw() > 0 && cost <= pool) candidates.push_back(&task);
    }
    // Equal age/power order is a deterministic project policy, not a retail promise.
    std::stable_sort(candidates.begin(), candidates.end(), [&](const auto* a, const auto* b) {
        if (a->state_entered != b->state_entered) return a->state_entered < b->state_entered;
        const auto* at = host_->type(a->type); const auto* bt = host_->type(b->type);
        if (!at || !bt) throw std::runtime_error("salvage generic combat power is unavailable");
        return at->combat_power > bt->combat_power;
    });
    auto remaining = pool; math::Fixed selected{};
    for (auto* task : candidates) {
        const auto cost = required(actions->build_remaining_cost(player.player, task->completion));
        if (cost.raw() <= 0 || remaining < cost) continue;
        remaining = required(math::subtract(remaining, cost)); selected = required(math::add(selected, cost));
        task->salvage = true;
    }
    required(funding->remove_goal_salvage(player.player, goal_id, selected));
    mark_galactic_tasks_changed();
    mark_native_state_changed();
}
} // namespace eawr::script::foc::ai
