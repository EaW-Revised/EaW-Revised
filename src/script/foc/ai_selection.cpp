#include "eawr/core/gc_profile.hpp"
#include "eawr/core/tick_profile.hpp"
#include "ai_engine_internal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace eawr::script::foc::ai {

using namespace engine_internal;

// PL-21/GS-31: see ai_engine.hpp.
std::uint64_t Engine::holding_goal(const PlayerAi& player, const sim::EntityId unit) const {
    if (const auto found = player.reserved.find(unit); found != player.reserved.end()) return found->second;
    const auto assignment = player.assigned.find(unit);
    if (assignment == player.assigned.end()) return 0;
    const auto force = player.taskforces.find(assignment->second);
    if (force == player.taskforces.end()) return 0;
    const auto running = player.running.find(force->second.plan);
    return running == player.running.end() ? 0 : running->second.goal;
}

// EX-01: the free store objects a potential plan may take, with their cost (the XY distance
// squared to the goal target, 0 without one).
std::vector<const ViewUnit*> Engine::freestore_list(const PlayerAi& player, const Goal& goal, const PlanDef& plan,
    const bool initial) const {
    core::tick_profile::Scope scope("serial.goal.free-store-inputs");
    std::vector<const ViewUnit*> out;
    if (player.galactic) {
        const auto input = galactic_selection(player, goal, plan);
        if (!input) return out;
        for (const auto& row : input->freestore) {
            const auto* unit = host_->view->find(row.object);
            if (!unit || unit->owner != player.player || player.assigned.contains(row.object)) continue;
            const auto held = player.reserved.find(row.object);
            if (held == player.reserved.end() || held->second == goal.id) out.push_back(unit);
        }
        return out;
    }
    const auto* account = host_->economy(player.player);
    for (const ViewUnit& unit : host_->view->units) {
        // PL-21/GS-31: a unit another goal holds stays in the free store, only marked. A proposal's selection takes no notice
        // of the mark; a maintenance pass offers the units of the goals it has released and not kept again.
        const std::uint64_t holder = holding_goal(player, unit.id);
        const bool offered = holder != goal.id && (initial || released(holder));
        if (!in_freestore(unit, player.player, offered)) continue;
        // WSW-47: proposals require an enabled, fully ready persistent source, admitted by the match.
        if (unit.planetary_weapon && (!host_->setup.allow_special_weapons || account == nullptr || !account->special_weapons_enabled
            || unit.planetary_weapon->readiness.raw() < math::Fixed::scale)) continue;
        if (const auto found = player.reserved.find(unit.id); found != player.reserved.end() && found->second != goal.id && !offered)
            continue;
        if (unit.health < data_.constants.health_low_threshold) continue;
        // PL-21: an engaged unit is a squadron that holds a combat cell, which it records only while it fights a team
        // (space-fighters FD-01); a squadron on a ship or on a lone craft is not engaged. A unit this goal holds stays offered.
        if (!plan.allow_engaged && holder != goal.id && unit.container && unit.combat_cell) continue;
        out.push_back(&unit);
    }
    return out;
}

// PL-31: the target's contrast list: entry 0 the target force, then one entry per enemy
// contrast category. Only the category entries carry the maximum contrast factor (tactical, PL-30).
std::vector<Contrast> Engine::contrast_list(const PlayerAi& player, const Goal& goal, const PlanDef& plan, Real max_factor,
    const bool surroundings) const {
    if (player.galactic) {
        std::vector<Contrast> result;
        const auto input = galactic_selection(player, goal, plan);
        if (input) for (const auto& row : input->contrast) result.push_back({row.category, to_single(row.force * max_factor)});
        return result;
    }
    static_cast<void>(plan);
    std::vector<Contrast> out;
    const Target* target = this->target(goal.target);
    if (target == nullptr) return out;
    const auto force = [&](std::uint64_t category) -> Real {
        if (target->object != 0) {
            const ViewUnit* unit = host_->view->find(target->object);
            if (unit == nullptr) return Real{};
            const AiType* type = host_->type(unit->type);
            // PL-34: the enemy force around the object, the object itself left out.
            if (surroundings)
                return grid_.force(*host_, *host_->view, reach_square(*unit, type), category, player.player, false, Real{}, unit->id);
            if (type == nullptr || (type->category_bits & category) == 0) return Real{};
            return type->combat_power;
        }
        if (const auto* zones = land_zones(*host_)) {
            const auto zone = zone_of_target(*zones, *target);
            return zone ? grid_.zone_force(*host_, *host_->view, *zone, category, player.player, false, Real{}, 0) : Real{};
        }
        return grid_.force(*host_, *host_->view, target->region, category, player.player, false, Real{}, 0);
    };
    // PL-30: the total entry is the target's threat as it stands; only the category entries carry the scale.
    const Real total = force(~std::uint64_t{0});
    out.push_back(Contrast{0, total});
    for (const std::uint64_t category : host_->contrast_order) {
        out.push_back(Contrast{category, total <= Real{} ? Real{} : to_single(force(category) * max_factor)});
    }
    if (total <= Real{}) {
        for (Contrast& entry : out) entry.force = Real{};
    }
    return out;
}

namespace {

// PL-33: the category breakdown passes when the force it leaves uncovered, each category's left share weighted by
// that category's part of the summed category targets, is at most the threshold.
bool contrast_passes(const std::vector<Contrast>& target, const std::vector<Contrast>& current, Real threshold) {
    Real total{};
    for (std::size_t index = 1; index < target.size(); ++index) total = to_single(total + target[index].force);
    Real uncovered{};
    for (std::size_t index = 1; index < target.size() && index < current.size(); ++index) {
        if (target[index].force <= Real{} || current[index].force <= Real{}) continue;
        const Real share = to_single(target[index].force / total);
        uncovered = to_single(uncovered + to_single(current[index].force / target[index].force) * share);
    }
    return !(threshold < uncovered);
}

// PL-33: the selection meets the contrast when the left share of the total entry is at most the threshold and the
// category breakdown passes.
bool contrast_met(const std::vector<Contrast>& target, const std::vector<Contrast>& current, Real threshold) {
    if (target.empty() || target.front().force <= Real{}) return true;
    if (threshold < current.front().force / target.front().force) return false;
    return contrast_passes(target, current, threshold);
}

// PL-30: how well a unit of this power covers the force left in a category.
Real cover_score(const Real force, const Real power, const Real factor) {
    const Real applied = to_single(power * factor);
    const Real ratio = std::max(to_single(force - applied), Real{}) / std::max(force, applied);
    return to_single(std::max(to_single(real(1) - ratio * ratio), Real{}) * factor);
}

bool can_count(const Host& host, const AiType& type, const std::vector<Contrast>& target) {
    for (std::size_t entry = 1; entry < target.size(); ++entry) {
        if (Real{} < target[entry].force && Real{} < average_contrast(host, type, target[entry].category)) return true;
    }
    return false;
}

bool has_escort_group(const PlanDef& plan) {
    return std::any_of(plan.taskforces.begin(), plan.taskforces.end(), [](const TaskForceDef& force) { return force.escort; });
}

struct CountedUnit {
    const AiType* type{};
    Real power{};
};

// PL-34: the two strength requirements of a plan with an escort group.
struct EscortContrast {
    std::vector<Contrast> main_target;
    std::vector<Contrast> escort_target;
    std::vector<Contrast> main_left;
    std::vector<Contrast> escort_left;
    Real threshold{};
    bool tested{};
    bool main_passes{};
    bool escort_passes{};

    void test_passes() {
        main_passes = !tested || contrast_passes(main_target, main_left, threshold);
        escort_passes = !tested || contrast_passes(escort_target, escort_left, threshold);
    }

    // Counted in the plan's group order, not in the order the units were picked.
    void recount(const Host& host, const PlanDef& plan, const PotentialPlan& potential, const std::vector<CountedUnit>& units) {
        main_left = main_target;
        escort_left = escort_target;
        bool met = false;
        for (std::size_t force = 0; force < plan.taskforces.size(); ++force) {
            for (std::size_t team = 0; team < plan.taskforces[force].teams.size(); ++team) {
                for (std::size_t unit = 0; unit < units.size(); ++unit) {
                    if (potential.taskforce_of_unit[unit] != force || potential.team_of_unit[unit] != team) continue;
                    const AiType* type = units[unit].type;
                    if (type == nullptr) continue;
                    const bool main = !plan.taskforces[force].escort && !met;
                    auto& left = main ? main_left : escort_left;
                    const Real power = units[unit].power;
                    left.front().force = to_single(left.front().force - power);
                    const auto entry = potential.contrast_indices[unit];
                    if (entry > 0 && entry < left.size()) {
                        const Real factor = average_contrast(host, *type, left[entry].category);
                        left[entry].force = to_single(left[entry].force - power * factor);
                    }
                    if (main) met = !tested || contrast_passes(main_target, main_left, threshold);
                }
            }
        }
        test_passes();
    }

    [[nodiscard]] bool met() const {
        return !tested || (contrast_met(main_target, main_left, threshold) && contrast_met(escort_target, escort_left, threshold));
    }
};

} // namespace

// PL-20 to PL-35: the marshallers select units for the goal's plan one at a time.
bool Engine::select_units(PlayerAi& player, const Goal& goal, PotentialPlan& potential, const bool initial) {
    const auto native_record_write = native_record_scope();
    native_record_changed(player.player, 2, goal.id); native_record_changed(player.player, 3, goal.id);
    core::tick_profile::Scope scope("serial.goal.unit-selection");
    mark_native_state_changed();
    if (player.galactic) return select_galactic_units(player, goal, potential, initial);
    const PlanDef& plan = plans_[potential.plan];
    potential.units.clear();
    potential.freestore.clear();
    potential.sources.clear();
    potential.producers.clear();
    potential.pool_tokens.clear();
    potential.cost = Real{};
    potential.taskforce_of_unit.clear();
    potential.team_of_unit.clear();
    potential.contrast_indices.clear();
    potential.valid = false;
    const Target* target = this->target(goal.target);
    Real target_x{}, target_y{};
    bool has_target = false;
    if (target != nullptr) {
        if (target->object != 0) {
            if (const ViewUnit* unit = host_->view->find(target->object)) {
                target_x = fixed(unit->position.x);
                target_y = fixed(unit->position.y);
                has_target = true;
            }
        } else {
            target_x = target->x;
            target_y = target->y;
            has_target = true;
        }
    }
    // Free store marshaller (PL-21).
    const std::vector<const ViewUnit*> store = plan.allow_free_store ? freestore_list(player, goal, plan, initial) : std::vector<const ViewUnit*>{};
    std::vector<Real> cost(store.size());
    Real max_cost{};
    {
        core::tick_profile::Scope distances("serial.goal.distances");
        for (std::size_t index = 0; index < store.size(); ++index) {
            cost[index] = has_target ? xy_distance_squared(store[index]->position, target_x, target_y) : Real{};
            max_cost = std::max(max_cost, cost[index]);
        }
    }
    std::vector<bool> allocated(store.size());
    // Plan marshaller (PL-22): the team layout and the proposal types.
    struct Slot {
        std::size_t taskforce{};
        std::size_t team{};
        std::int32_t count{};
    };
    std::vector<Slot> layout;
    std::vector<tactical::TypeId> proposals;
    const auto* account = host_->economy(player.player);
    // SAE-13: retain the positive-room gate; each pooled reserve is also weighed against the open slots below.
    std::optional<bool> pool_room;
    const auto has_pool_room = [&] {
        if (!pool_room) pool_room = account && unit_space_available(*account) > 0;
        return *pool_room;
    };
    Real credits = fixed(host_->credits(player.player));
    // WAS-25: a funded goal can restore its own allocation without charging again.
    if (const auto own = player.reserved_credits.find(goal.id); own != player.reserved_credits.end())
        credits = credits + own->second;
    const auto pooled_count = [&](tactical::TypeId type) {
        std::int64_t count = 0;
        if (account != nullptr) for (std::size_t index = 0; index < account->pool_tokens.size(); ++index) {
            const auto reserved = player.reserved_pool_tokens.find(account->pool_tokens[index]);
            if (index < account->pool.size() && account->pool[index] == type
                && (reserved == player.reserved_pool_tokens.end() || reserved->second == goal.id)) ++count;
        }
        for (std::size_t i = 0; i < potential.units.size(); ++i) {
            if (potential.units[i] == type && potential.sources[i] == 1) --count;
        }
        return count;
    };
    const auto pooled_token = [&](tactical::TypeId type) -> std::uint64_t {
        if (account == nullptr) return 0;
        for (std::size_t index = 0; index < account->pool_tokens.size(); ++index) {
            const auto token = account->pool_tokens[index];
            const auto reserved = player.reserved_pool_tokens.find(token);
            if (index < account->pool.size() && account->pool[index] == type
                && (reserved == player.reserved_pool_tokens.end() || reserved->second == goal.id)
                && std::find(potential.pool_tokens.begin(), potential.pool_tokens.end(), token) == potential.pool_tokens.end()) return token;
        }
        return 0;
    };
    // SAE-13: a pooled reserve takes the population the reinforce command charges for it.
    const auto pooled_population = [&](tactical::TypeId type, std::uint64_t token) -> std::int64_t {
        if (account != nullptr)
            for (const auto& row : account->reserves) if (row.token == token) return row.population;
        const auto& rules = host_->ai_world->economy();
        if (rules.campaign) {
            for (const auto& [id, population] : rules.campaign_population) if (id == type) return population;
            return 0;
        }
        for (const auto& menu : rules.menus) if (const auto* option = menu.find(type)) return option->population;
        return 0;
    };
    // SAE-13 (debug build): the pooled reserves this plan already took and this one must fit the open slots together.
    const auto pool_fits = [&](tactical::TypeId type) {
        std::int64_t needed = pooled_population(type, pooled_token(type));
        for (std::size_t i = 0; i < potential.units.size(); ++i)
            if (potential.sources[i] == 1) needed += pooled_population(potential.units[i], potential.pool_tokens[i]);
        return needed <= unit_space_available(*account);
    };
    for (std::size_t tf = 0; tf < plan.taskforces.size(); ++tf) {
        for (std::size_t team = 0; team < plan.taskforces[tf].teams.size(); ++team) {
            layout.push_back(Slot{tf, team, 0});
            for (const tactical::TypeId type : plan.taskforces[tf].teams[team].types) {
                const AiType* info = host_->type(type);
                if (info != nullptr && info->space_special_weapon && !host_->setup.allow_special_weapons) continue;
                if (std::find(proposals.begin(), proposals.end(), type) != proposals.end()) continue;
                bool present = false;
                for (const ViewUnit* unit : store) present = present || unit->type == type;
                // SAE-13: the reinforcement pool is proposed in a campaign battle too (the parent mode's persistent reserves).
                // SAE-14: a campaign battle also offers production as a skirmish does.
                if (account != nullptr) {
                    if (plan.allow_free_store) present = present || pooled_count(type) > 0;
                    else if (!plan.magic) {
                        // Filter new purchases before team draws. Playback consumes the recorded orders directly.
                        // Skirmish loads an empty list for neutral types. Other providers may omit the metadata.
                        if (host_->setup.domain == tactical::BattleDomain::space && !host_->setup.perception.campaign_game
                            && info && info->affiliations) {
                            const auto buyer = host_->players.find(player.player);
                            const auto& factions = *info->affiliations;
                            if (buyer == host_->players.end()
                                || std::find(factions.begin(), factions.end(), buyer->second->faction) == factions.end()) continue;
                        }
                        present = producer(player.player, type, target != nullptr ? target->object : 0) != 0;
                    }
                }
                if (present) proposals.push_back(type);
            }
        }
    }
    // PL-22: each proposed type draws its own start among only its eligible teams.
    // A singleton list consumes no random draw (PE-11).
    std::vector<std::vector<std::size_t>> teams_of_type(proposals.size());
    std::vector<std::size_t> starts(proposals.size());
    for (std::size_t index = 0; index < proposals.size(); ++index) {
        auto& teams = teams_of_type[index];
        for (std::size_t slot = 0; slot < layout.size(); ++slot) {
            const TeamDef& team = plan.taskforces[layout[slot].taskforce].teams[layout[slot].team];
            if (std::find(team.types.begin(), team.types.end(), proposals[index]) != team.types.end()) teams.push_back(slot);
        }
        if (!teams.empty()) {
            core::tick_profile::Scope draw("serial.goal.ordered-rng");
            starts[index] = static_cast<std::size_t>(stream(player).range(0, static_cast<std::int32_t>(teams.size()) - 1));
        }
    }
    std::vector<std::int32_t> tf_size(plan.taskforces.size());
    std::vector<Real> tf_force(plan.taskforces.size());
    std::vector<std::uint64_t> tf_categories(plan.taskforces.size());
    // Contrast marshaller (PL-30).
    const auto plan_history = player.plan_outcomes.find({potential.plan, goal.target});
    const Real failures = real(recent_failures(plan_history == player.plan_outcomes.end() ? nullptr : &plan_history->second));
    const Real adjust = to_single(failures * plan.per_failure_contrast_adjust);
    const Real max_scale = to_single(plan.max_contrast + adjust);
    const Real min_scale = to_single(plan.min_contrast + adjust);
    const bool contrast = target != nullptr && !plan.ignore_target;
    potential.threshold = contrast && Real{} < max_scale ? to_single(real(1) - min_scale / max_scale) : Real{};
    potential.target_contrast = contrast
        ? contrast_list(player, goal, plan, to_single(max_scale * mode_contrast_multiplier(player.difficulty, host_->setup.domain)))
        : std::vector<Contrast>{};
    potential.current_contrast = potential.target_contrast;
    const bool escorted = contrast && has_escort_group(plan);
    EscortContrast escort;
    std::vector<CountedUnit> counted;
    if (escorted) {
        escort.main_target = escort.main_left = potential.target_contrast;
        escort.escort_target = escort.escort_left = contrast_list(player, goal, plan,
            to_single(max_scale * mode_contrast_multiplier(player.difficulty, host_->setup.domain)), true);
        escort.threshold = potential.threshold;
        // Every type the plan names decides this, whether or not one is there to take.
        for (const TaskForceDef& force : plan.taskforces) {
            const auto& target_list = force.escort ? escort.escort_target : escort.main_target;
            for (const TeamDef& team : force.teams) {
                for (const tactical::TypeId type : team.types) {
                    const AiType* info = host_->type(type);
                    escort.tested = escort.tested || (info != nullptr && can_count(*host_, *info, target_list));
                }
            }
        }
        escort.test_passes();
    }
    const auto still_needs = [&] {
        for (const Slot& slot : layout) {
            if (slot.count < plan.taskforces[slot.taskforce].teams[slot.team].min_count) return true;
        }
        for (std::size_t tf = 0; tf < plan.taskforces.size(); ++tf) {
            if (tf_force[tf] < plan.taskforces[tf].minimum_force || tf_size[tf] < plan.taskforces[tf].minimum_size) return true;
        }
        for (const std::uint64_t category : plan.required_categories) {
            bool matched = false;
            for (const std::uint64_t bits : tf_categories) matched = matched || (bits & category) != 0;
            if (!matched) return true;
        }
        return false;
    };
    // PL-26 (debug build, contrast marshaller weight): once the category breakdown passes, a type that covers nothing
    // stays wanted (weight 0) only when a need is open: the total entry (total_open below), or its own: a team of the type
    // under its minimum, such a team's TaskForce under its minimum force or size, or a required category the type has that
    // nothing selected has matched. A plan-wide unmet minimum of another team does not keep an optional escort team's type in.
    const auto type_needed = [&](tactical::TypeId type) {
        const AiType* info = host_->type(type);
        if (info != nullptr) {
            for (const std::uint64_t category : plan.required_categories) {
                if ((info->category_bits & category) == 0) continue;
                bool matched = false;
                for (const std::uint64_t bits : tf_categories) matched = matched || (bits & category) != 0;
                if (!matched) return true;
            }
        }
        for (const Slot& slot : layout) {
            const TeamDef& team = plan.taskforces[slot.taskforce].teams[slot.team];
            if (std::find(team.types.begin(), team.types.end(), type) == team.types.end()) continue;
            if (!team.percentage_based && slot.count < team.min_count) return true;
            if (tf_force[slot.taskforce] < plan.taskforces[slot.taskforce].minimum_force) return true;
            if (tf_size[slot.taskforce] < plan.taskforces[slot.taskforce].minimum_size) return true;
        }
        return false;
    };
    const auto type_power = [&](tactical::TypeId id) {
        const AiType* type = host_->type(id);
        return type == nullptr ? Real{} : type->combat_power;
    };
    // PL-30: a free-store object counts at its power times its health share; a unit still to be built at full power.
    const auto unit_power = [&](tactical::TypeId id, std::size_t object) {
        return object < store.size() ? to_single(type_power(id) * store[object]->health) : type_power(id);
    };
    // PL-26: the total entry still holds force and the type counts against one of the target's categories.
    const auto total_open = [&](const AiType& info) {
        if (potential.current_contrast.empty() || !(Real{} < potential.current_contrast.front().force)) return false;
        for (std::size_t entry = 1; entry < potential.target_contrast.size(); ++entry) {
            if (Real{} < potential.target_contrast[entry].force
                && Real{} < average_contrast(*host_, info, potential.target_contrast[entry].category)) return true;
        }
        return false;
    };
    // HA-03: the first free-store object of the type answers for it with its own script, a squadron through its first craft.
    // An object the scheduler does not attach (a native stand-in, SOS-44) counts as running, a root that never loaded does not.
    const auto runs_object_script = [&](const tactical::TypeId type) {
        const auto first = std::find_if(store.begin(), store.end(), [&](const ViewUnit* unit) { return unit->type == type; });
        if (first == store.end()) return false;
        const ViewUnit* unit = *first;
        if (unit->is_team()) unit = unit->members.empty() ? nullptr : host_->view->find(unit->members.front());
        const AiType* body = unit == nullptr ? nullptr : host_->type(unit->type);
        return body != nullptr && (body->hero_object_script || body->special_weapon_object_script) && !host_->object_script_omitted(*body)
            && !std::binary_search(host_->ended_object_scripts.begin(), host_->ended_object_scripts.end(), unit->id);
    };
    std::vector<std::size_t> contrast_index(proposals.size());
    std::vector<bool> erased(proposals.size());
    // PL-34: the score of a type against the lists of the groups it can join; none when it has to stay out.
    const auto escort_weight = [&](const std::size_t index, const AiType& info, const Real power) -> std::optional<Real> {
        bool joins_main = false;
        bool joins_escort = false;
        for (const std::size_t slot : teams_of_type[index]) {
            (plan.taskforces[layout[slot].taskforce].escort ? joins_escort : joins_main) = true;
        }
        Real top{};
        contrast_index[index] = 0;
        const auto search = [&](const std::vector<Contrast>& left) {
            for (std::size_t entry = 1; entry < left.size(); ++entry) {
                if (!(Real{} < left[entry].force)) continue;
                if (!(joins_main && Real{} < escort.main_target[entry].force)
                    && !(joins_escort && Real{} < escort.escort_target[entry].force)) continue;
                const Real value = cover_score(left[entry].force, power, average_contrast(*host_, info, left[entry].category));
                if (top < value) {
                    top = value;
                    contrast_index[index] = entry;
                }
            }
        };
        if (joins_main) search(escort.main_left);
        if (joins_escort || escort.main_passes) search(escort.escort_left);
        if (Real{} < top) return to_single(top * real(2));
        const bool fills_main = joins_main && escort.main_passes;
        const bool fills_escort = joins_escort && escort.escort_passes;
        if (!fills_main && !fills_escort) return std::nullopt;
        const bool open = (fills_main && Real{} < escort.main_left.front().force)
            || (fills_escort && Real{} < escort.escort_left.front().force);
        if (open && ((joins_main && can_count(*host_, info, escort.main_target))
                || (joins_escort && can_count(*host_, info, escort.escort_target)))) return Real{};
        if (type_needed(proposals[index])) return Real{};
        return std::nullopt;
    };
    for (;;) {
        std::vector<Real> weights(proposals.size(), -huge);
        std::vector<std::size_t> allocation(proposals.size(), store.size());
        for (std::size_t index = 0; index < proposals.size(); ++index) {
            if (erased[index]) continue;
            const tactical::TypeId type = proposals[index];
            const AiType* info = host_->type(type);
            Real weight{};
            bool reject = false;
            // Free store: the nearest unallocated object of the type.
            std::size_t best = store.size();
            for (std::size_t object = 0; object < store.size(); ++object) {
                if (allocated[object] || store[object]->type != type) continue;
                if (best == store.size() || cost[object] < cost[best]) best = object;
            }
            allocation[index] = best;
            // WSW-47: these are persistent free-store objects, never new production.
            if (info != nullptr && info->space_special_weapon && best == store.size()) {
                erased[index] = true;
                continue;
            }
            if (best != store.size() && Real{} < max_cost) weight = weight + to_single(real(1) - cost[best] / max_cost);
            // Tech tree (tactical): Tech_Level / 5 * 2.
            if (info != nullptr) weight = weight + to_single(to_single(real(info->tech_level) / real(5)) * real(2));
            // Plan: the first team of the type with room.
            Real plan_weight = huge;
            for (const Slot& slot : layout) {
                const TeamDef& team = plan.taskforces[slot.taskforce].teams[slot.team];
                if (std::find(team.types.begin(), team.types.end(), type) == team.types.end()) continue;
                if (team.percentage_based) {
                    plan_weight = real(1);
                    break;
                }
                if (slot.count < team.max_count) {
                    plan_weight = to_single(real(1) - real(slot.count) / real(team.max_count));
                    break;
                }
            }
            if (plan_weight == huge) reject = true;
            // HA-03, HA-05: a plan that admits the candidate's kind asks a hero (or special weapon in space) through the script
            // its live object runs, else its type's, and its score needs an escort count that never grows: the candidate is
            // never chosen. Without either script it is an ordinary unit. It still joins through a plan that denies its kind and through Collect_All_Free_Units. In a battle
            // with a parent mode, a candidate with no object in the free store is not asked and stays an ordinary unit.
            const bool hero = info != nullptr && (info->hero_candidate || info->hero_object_script);
            const bool special_weapon = info != nullptr && (info->special_weapon_candidate || info->special_weapon_object_script);
            if (!reject && !plan.magic && (hero || special_weapon)
                && (plan.allow_heroes || !hero) && (plan.allow_special_weapons || !special_weapon)
                && (!host_->setup.perception.campaign_game || best != store.size())
                && (info->hero_candidate || info->special_weapon_candidate || runs_object_script(type))) reject = true;
            weight = weight + (reject ? Real{} : plan_weight);
            // SAE-03: pooled combat units or affordable new production, after the plan gate.
            if (!reject && best == store.size() && !plan.magic) {
                if (plan.allow_free_store) {
                    if (pooled_count(type) <= 0 || !has_pool_room() || !pool_fits(type)) {
                        erased[index] = true;
                        continue;
                    }
                } else {
                    const auto factory = producer(player.player, type, target != nullptr ? target->object : 0);
                    const auto* option = build_option(player.player, type, factory);
                    const auto allowed = option != nullptr && tactical::production_allowed(*option, true, [&](tactical::TypeId counted) {
                        auto counts = host_->ai_world->production_counts(player.player, counted);
                        for (std::size_t selected = 0; selected < potential.units.size(); ++selected) {
                            if (potential.units[selected] == counted && potential.sources[selected] == 2) {
                                ++counts.current_player; ++counts.current_allies;
                                ++counts.lifetime_player; ++counts.lifetime_allies;
                            }
                        }
                        return counts;
                    });
                    if (option == nullptr || credits < potential.cost + fixed(option->price)
                        || !allowed
                        || (option->kind == tactical::BuildKind::structure
                            && std::find(potential.producers.begin(), potential.producers.end(), factory) != potential.producers.end())) {
                        erased[index] = true;
                        continue;
                    }
                    // Debug build SAE-E04: feasible tactical production contributes 1.
                    weight = weight + real(1);
                }
            }
            // Contrast.
            if (!reject) {
                Real contrast_weight{};
                if (plan.ignore_target) {
                    contrast_weight = [&] {
                        core::tick_profile::Scope draw("serial.goal.ordered-rng");
                        return stream(player).uniform(Real{}, to_single(type_power(type) / real(500)));
                    }();
                } else if (escorted && info != nullptr) {
                    const auto scored = escort_weight(index, *info, unit_power(type, best));
                    reject = !scored;
                    contrast_weight = scored.value_or(Real{});
                } else if (contrast && info != nullptr) {
                    Real top{};
                    std::size_t top_index = 0;
                    for (std::size_t entry = 1; entry < potential.current_contrast.size(); ++entry) {
                        const Real force = potential.current_contrast[entry].force;
                        if (!(Real{} < force)) continue;
                        const Real factor = average_contrast(*host_, *info, potential.current_contrast[entry].category);
                        const Real value = cover_score(force, unit_power(type, best), factor);
                        if (top < value) {
                            top = value;
                            top_index = entry;
                        }
                    }
                    contrast_index[index] = top_index;
                    // PL-26: a unit that still covers left category force weighs its doubled score, met contrast or
                    // not. One that covers nothing is rejected unless the breakdown passes and a need is open.
                    if (Real{} < top) {
                        contrast_weight = to_single(top * real(2));
                    } else if (!contrast_passes(potential.target_contrast, potential.current_contrast, potential.threshold)) {
                        reject = true;
                    } else if (total_open(*info) || type_needed(type)) {
                        contrast_weight = Real{};
                    } else {
                        reject = true;
                    }
                }
                weight = weight + contrast_weight;
            }
            weights[index] = reject ? -huge : to_single(weight);
        }
        // PL-24: unit variety. A type holding half the selection yields while another can go in.
        if (!potential.units.empty()) {
            // Retail updates proposal weights in order, so a later candidate sees
            // earlier variety rejections and the last viable candidate survives.
            for (std::size_t index = 0; index < proposals.size(); ++index) {
                if (!(-huge < weights[index])) continue;
                bool other = false;
                for (std::size_t alternative = 0; alternative < proposals.size(); ++alternative) {
                    other = other || (alternative != index && -huge < weights[alternative]);
                }
                const auto count = std::count(potential.units.begin(), potential.units.end(), proposals[index]);
                if (other && static_cast<std::size_t>(count) * 2 >= potential.units.size()) weights[index] = -huge;
            }
        }
        std::size_t pick = proposals.size();
        for (std::size_t index = 0; index < proposals.size(); ++index) {
            if (!(-huge < weights[index])) continue;
            if (pick == proposals.size() || weights[pick] < weights[index]) pick = index;
        }
        if (pick == proposals.size()) break;
        const tactical::TypeId type = proposals[pick];
        const std::size_t object = allocation[pick];
        potential.units.push_back(type);
        potential.contrast_indices.push_back(contrast_index[pick]);
        potential.freestore.push_back(object == store.size() ? 0 : store[object]->id);
        const std::uint8_t source = object != store.size() ? 0 : (plan.allow_free_store ? 1 : 2);
        potential.sources.push_back(source);
        potential.producers.push_back(source == 2 ? producer(player.player, type, target != nullptr ? target->object : 0) : 0);
        potential.pool_tokens.push_back(source == 1 ? pooled_token(type) : 0);
        if (source == 2) {
            const auto* option = build_option(player.player, type, producer(player.player, type));
            if (option != nullptr) potential.cost = to_single(potential.cost + fixed(option->price));
        }
        if (object != store.size()) allocated[object] = true;
        // The team: rotate this type's eligible teams from its own drawn start.
        const auto& teams = teams_of_type[pick];
        std::size_t chosen = layout.size();
        const auto choose_team = [&](const bool either_side) {
            for (std::size_t step = 0; step < teams.size(); ++step) {
                const std::size_t slot = teams[(starts[pick] + step) % teams.size()];
                const TaskForceDef& force = plan.taskforces[layout[slot].taskforce];
                if (!either_side && (force.escort ? escort.escort_passes && !escort.main_passes
                                                  : escort.main_passes && !escort.escort_passes)) continue;
                const TeamDef& team = force.teams[layout[slot].team];
                if (team.percentage_based || layout[slot].count < team.max_count) {
                    chosen = slot;
                    break;
                }
            }
        };
        // PL-34: the groups of the side that still lacks strength come first.
        if (escorted) choose_team(false);
        if (chosen == layout.size()) choose_team(true);
        if (chosen == layout.size()) {
            if (!teams.empty()) chosen = teams[starts[pick]];
        }
        const std::size_t tf = chosen == layout.size() ? 0 : layout[chosen].taskforce;
        if (chosen != layout.size()) ++layout[chosen].count;
        potential.taskforce_of_unit.push_back(tf);
        potential.team_of_unit.push_back(chosen == layout.size() ? 0 : layout[chosen].team);
        ++tf_size[tf];
        tf_force[tf] = to_single(tf_force[tf] + type_power(type));
        if (const AiType* info = host_->type(type)) tf_categories[tf] |= info->category_bits;
        // PL-32: the unit's contrast leaves the target's.
        if (escorted) {
            counted.push_back({host_->type(type), unit_power(type, object)});
            escort.recount(*host_, plan, potential, counted);
            potential.current_contrast = escort.main_left;
        } else if (!potential.current_contrast.empty()) {
            const Real power = unit_power(type, object);
            const std::size_t entry = contrast_index[pick];
            if (entry < 1) {
                potential.current_contrast.front().force = to_single(potential.current_contrast.front().force - power);
            } else if (const AiType* info = host_->type(type)) {
                const Real factor = average_contrast(*host_, *info, potential.current_contrast[entry].category);
                potential.current_contrast[entry].force = to_single(potential.current_contrast[entry].force - power * factor);
                potential.current_contrast.front().force = to_single(potential.current_contrast.front().force - power);
            }
        }
    }
    // PL-25: the plan's validity.
    bool valid = true;
    if (potential.units.empty()) {
        valid = false;
        for (const TaskForceDef& tf : plan.taskforces) valid = valid || tf.required;
    }
    if (still_needs()) valid = false;
    if (escorted ? !escort.met() : contrast && !contrast_met(potential.target_contrast, potential.current_contrast, potential.threshold))
        valid = false;
    potential.valid = valid;
    return valid;
}

bool Engine::production_time_allowed(const PlayerAi& player, const Goal& goal) const {
    if (player.galactic) {
        gc_profile::Scope profile_scope(gc_profile::Phase::goal_time);
        if (!goal.potential) return false;
        const auto estimate = galactic_estimate(player, goal, *goal.potential, false);
        const auto linear = galactic_estimate(player, goal, *goal.potential, true);
        return estimate.feasible && linear.feasible && ai::production_time_allowed(
            *player.functions.at(goal.function).goal, linear.seconds, estimate.seconds);
    }
    // SAE-09: tactical selection resets its activation estimate to zero; only galactic
    // selection computes production travel/queue time. SAE-05 rejects only an estimate
    // exceeding a positive limit, so zero never rejects here. Feasibility remains SAE-03.
    return true;
}

// GS-21: a potential plan is still valid when its units are still there for it.
bool Engine::test_valid(PlayerAi& player, Goal& goal) {
    const auto native_record_write = native_record_scope();
    native_record_changed(player.player, 2, goal.id); native_record_changed(player.player, 3, goal.id);
    mark_native_state_changed();
    if (!goal.potential || !goal.potential->valid) return false;
    if (goal.plan != 0) {
        if (!player.running.contains(goal.plan)) return false;
        // GS-31: a unit of the running plan that another goal reserved after the pass released it ends the plan's claim.
        if (!player.galactic)
            for (const sim::EntityId object : goal.potential->freestore)
                if (const auto held = object ? player.reserved.find(object) : player.reserved.end();
                    held != player.reserved.end() && held->second != goal.id) return false;
        return true;
    }
    if (player.galactic) {
        const SelectionWindow window(*this); // #7056: one selector input for the three checks of this goal
        return select_units(player, goal, *goal.potential)
            && production_time_allowed(player, goal) && galactic_fundable(player, goal, true);
    }
    if (!goal.potential->reserved && !goal.potential->funded)
        return select_units(player, goal, *goal.potential) && production_time_allowed(player, goal);
    for (const sim::EntityId object : goal.potential->freestore) {
        if (object == 0) continue;
        const ViewUnit* unit = host_->view->find(object);
        if (unit == nullptr || !in_freestore(*unit, player.player)) return false;
        if (const auto found = player.reserved.find(object); found != player.reserved.end() && found->second != goal.id) return false;
    }
    return true;
}

// GS-22: the contrast test of an active goal.
bool Engine::test_target_contrast(PlayerAi& player, Goal& goal) {
    const auto native_record_write = native_record_scope();
    native_record_changed(player.player, 2, goal.id); native_record_changed(player.player, 3, goal.id);
    mark_native_state_changed();
    if (!goal.potential || !goal.potential->valid) return false;
    if (goal.plan != 0) {
        if (player.galactic) {
            // Galactic allocations have separate channel, escort and garrison contrast.
            const Target* target = this->target(goal.target);
            return target == nullptr || target->object == 0 || host_->view->find(target->object) != nullptr;
        }
        if (!player.running.contains(goal.plan)) return false;
        const Target* target = this->target(goal.target);
        if (target && target->object != 0 && !host_->view->find(target->object)) return false;
        auto& potential = *goal.potential;
        // GS-22: an allocated object may have left the free store. Only a competing
        // reservation invalidates it; absence does not select a replacement unit.
        for (std::size_t i = 0; i < potential.units.size(); ++i) {
            const auto object = potential.freestore[i];
            const auto* unit = object ? host_->view->find(object) : nullptr;
            if (unit && unit->owner == player.player) {
                const auto held = player.reserved.find(object);
                if (held != player.reserved.end() && held->second != goal.id) return potential.valid = false;
            }
            if (potential.sources[i] == 1) {
                const auto token = potential.pool_tokens[i];
                const auto* account = host_->economy(player.player);
                if (account && std::find(account->pool_tokens.begin(), account->pool_tokens.end(), token) != account->pool_tokens.end()) {
                    const auto held = player.reserved_pool_tokens.find(token);
                    if (held == player.reserved_pool_tokens.end() || held->second != goal.id) return potential.valid = false;
                }
            }
            // Completed/released build allocations no longer own a pad. The retained
            // live pad list is shortened by the execution completion/release path.
            const auto& pads = player.running.at(goal.plan).reserved_pads;
            if (potential.sources[i] == 2
                && std::find(pads.begin(), pads.end(), potential.producers[i]) != pads.end()) {
                const auto* held = pad_claim(potential.producers[i]);
                if (held == nullptr || held->player != player.player || held->goal != goal.id)
                    return potential.valid = false;
            }
        }
        const PlanDef& definition = plans_[potential.plan];
        if (definition.ignore_target || potential.target_contrast_disabled) return true;
        const bool escorted = has_escort_group(definition);
        // PL-34: a plan whose selection tested no strength took no category, and is never tested later.
        if (escorted && std::none_of(potential.contrast_indices.begin(), potential.contrast_indices.end(),
                [](const std::size_t entry) { return entry > 0; })) return true;
        const auto history = player.plan_outcomes.find({potential.plan, goal.target});
        const Real failures = real(recent_failures(history == player.plan_outcomes.end() ? nullptr : &history->second));
        const Real adjustment = to_single(failures * definition.per_failure_contrast_adjust);
        const Real maximum = to_single(definition.max_contrast + adjustment);
        const Real minimum = to_single(definition.min_contrast + adjustment);
        potential.threshold = Real{} < maximum ? to_single(real(1) - minimum / maximum) : Real{};
        const Real scale = to_single(maximum * mode_contrast_multiplier(player.difficulty, host_->setup.domain));
        potential.target_contrast = contrast_list(player, goal, definition, scale);
        potential.current_contrast = potential.target_contrast;
        if (potential.current_contrast.empty()) return true;
        std::vector<CountedUnit> counted(potential.units.size());
        // PL-32/GS-22: apply the retained categories, using the live object's type
        // and health when still owned. An absent allocation retains its authored type.
        for (std::size_t i = 0; i < potential.units.size(); ++i) {
            const auto* unit = potential.freestore[i] ? host_->view->find(potential.freestore[i]) : nullptr;
            if (unit && unit->owner != player.player) unit = nullptr;
            const auto* type = host_->type(unit ? unit->type : potential.units[i]);
            if (!type) continue;
            const Real power = to_single(type->combat_power * (unit ? unit->health : real(1)));
            if (escorted) {
                counted[i] = {type, power};
                continue;
            }
            potential.current_contrast.front().force = to_single(potential.current_contrast.front().force - power);
            const auto category = potential.contrast_indices.at(i);
            if (category > 0 && category < potential.current_contrast.size()) {
                const Real factor = average_contrast(*host_, *type, potential.current_contrast[category].category);
                potential.current_contrast[category].force = to_single(potential.current_contrast[category].force - power * factor);
            }
        }
        if (escorted) {
            EscortContrast escort;
            escort.main_target = potential.target_contrast;
            escort.escort_target = contrast_list(player, goal, definition, scale, true);
            escort.threshold = potential.threshold;
            escort.tested = true;
            escort.recount(*host_, definition, potential, counted);
            potential.current_contrast = escort.main_left;
            return potential.valid = escort.met();
        }
        return potential.valid = contrast_met(potential.target_contrast, potential.current_contrast, potential.threshold);
    }
    if (!goal.potential->reserved) return test_valid(player, goal);
    if (!test_valid(player, goal)) return false;
    const PlanDef& plan = plans_[goal.potential->plan];
    if (plan.ignore_target || goal.potential->target_contrast_disabled || goal.target == 0) return true;
    if (goal.potential->funded) return true; // WAS-25: restoration retains the original allocation
    return select_units(player, goal, *goal.potential);
}

} // namespace eawr::script::foc::ai
