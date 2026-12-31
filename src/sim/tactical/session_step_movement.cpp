#include "eawr/core/load_profile.hpp"
#include "entity_lookup.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "blast_internal.hpp"
#include "fighters_internal.hpp"
#include "motion_internal.hpp"
#include "orders_internal.hpp"
#include "staging.hpp"
#include "session_tick.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"

#include "../../../third_party/entt/single_include/entt/entt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>


namespace eawr::sim::tactical {

core::Result<void> session_detail::Tick::gather() {
    // Movement phase (#70): before this tick's commands, workers advance every unit that follows
    // a plan to completed tick + 1 in disjoint slots, so an order acts from the next frame (MV-02).
    gather_.emplace();
    gather_.value().tick_work.emplace();
    gather_.value().reinforcement_work.emplace();
    gather_.value().movement_builds.emplace();
    // The map walk gathers only stable handles. Workers gather each unit's component values,
    // initial position and optional craft view together into disjoint ascending-ID slots.
    mark("sorted_live", true);
    std::optional<core::tick_profile::Scope> setup_scope("serial.tactical.gather.setup");
    auto& scratch = impl_->gather_scratch;
    auto& handles = scratch.handles;
    handles.assign(impl_->handles.begin(), impl_->handles.end());
    auto& moving = gather_.value().moving.emplace(std::move(scratch.units));
    moving.resize(handles.size());
    auto& starts = gather_.value().starts.emplace(std::move(scratch.starts));
    starts.resize(handles.size());
    auto& gathered_crafts = gather_.value().gathered_crafts.emplace(std::move(scratch.crafts));
    gathered_crafts.assign(handles.size(), std::nullopt);
    setup_scope.reset();
    const bool all_units = impl_->victory.condition == VictoryCondition::all_enemy_units_destroyed;
    if (all_units) gather_.value().victory_parts.emplace();
    // Below 256 units, the quiet melee sample's gather took more time on four workers than
    // inline for these small component copies. Keep that small phase as one
    // executor partition; larger gathers use the usual fixed ranges. The cutoff is work
    // scheduling only, independent of worker count and authoritative state (#892).
    const auto gather_partitions = handles.size() < 256 ? std::size_t{1} : tick_partition_count;
    const auto gathered = executor.execute_phase("gather", gather_partitions, [&](const std::size_t partition) {
        const auto range = gather_partitions == 1 ? PartitionRange{0, handles.size()} : partition_range(partition, handles.size());
        for (auto index = range.begin; index < range.end; ++index) {
            const auto [id, handle] = handles[index];
            moving[index] = impl_->live_at(id, handle, &moving[index]);
            // WHE-51: these are derived scratch values. Early projectile delivery
            // reads the carried current modes before this ship's ability service.
            impl_->refresh_damage_modes(moving[index]);
            // SAE-10: retain only prevention objects in the existing worker gather.
            if (!impl_->reinforcement_searches.empty()
                && impl_->economy.prevention_of(moving[index].state.type_id) != nullptr) {
                gather_.value().prevention_ids[partition].push_back(id);
            }
            // WBF-35: count relevant objects in the existing worker gather, never a
            // serial world scan for each destruction/conversion.
            if (all_units
                && std::binary_search(impl_->victory.relevant_types.begin(), impl_->victory.relevant_types.end(),
                    moving[index].state.type_id)) {
                const auto owner = std::lower_bound(impl_->setup.players.begin(), impl_->setup.players.end(),
                    moving[index].state.owner, [](const Player& player, const PlayerId value) { return player.player_id < value; });
                ++gather_.value().victory_parts.value()[partition][static_cast<std::size_t>(owner - impl_->setup.players.begin())];
            }
            // EN-08: expire the temporary disable in the partitioned gather, before movement.
            if (moving[index].durability) {
                moving[index].engines_recovered = service_disabled_engines(*moving[index].durability, tick);
                // EN-09: a speed recovery releases a pending formation move for replanning.
                // FD-64/UFS-33: recovery preserves failed-search history and its retry deadline.
                if (moving[index].engines_recovered && moving[index].formation && moving[index].motion
                    && !moving[index].formation->failure_frame) {
                    moving[index].motion->target = moving[index].formation->destination;
                    moving[index].motion->kind = MotionKind::path;
                    moving[index].formation.reset();
                }
            }
            starts[index] = {id, moving[index].state.position};
            // WWP-51: rotate existing history in the partitioned gather, before movement.
            // The first displacement initializes it below; stationary units keep their bytes.
            if (moving[index].position_history) {
                auto& history = moving[index].position_history;
                const auto before = history->previous;
                history = PositionHistory{moving[index].state.position, before};
            }
            const auto flight = impl_->crafts.find(id);
            if (flight != impl_->crafts.end()) {
                gathered_crafts[index] = CraftView{id, moving[index].state.position, flight->second,
                    impl_->motion.squadrons.find_craft(moving[index].state.type_id)};
            }
        }
    });
    if (!gathered) return core::Result<void>::failure(gathered.error());
    if (all_units) {
        for (const auto& part : gather_.value().victory_parts.value()) for (std::size_t owner = 0; owner < impl_->setup.players.size(); ++owner) {
            victory_counts_[owner] += part[owner];
        }
    }
    mark("sorted_live", false);
    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::prepare_squadron_frames(detail::MapStage<SquadronState>& minds,
    std::map<EntityId, SquadronFrame>& squadron_frames, std::map<EntityId, EntityId>& craft_squadron,
    const SquadronTable& squadron_table, std::vector<LiveUnit>& moving, const math::Fixed& idle_reach) {
    const auto waiting = waiting_flights(minds);
    for (const auto& squadron : impl_->squadrons) {
        const auto mind = minds.find(squadron.container);
        if (mind == minds.end()) continue;
        auto& state = minds.at(mind->first);
        SquadronFrame frame;
        frame.state = &state;
        frame.live_roster = squadron.members;
        frame.profile = squadron_table.find_squadron(state.squadron_type);
        for (const auto member : squadron.members) {
            const auto* view = craft_view(member);
            if (view == nullptr || view->profile == nullptr) continue;
            // WMV-44: gather the live team's base-speed limit in the existing roster pass.
            frame.base_max_speed = frame.leader == invalid_entity_id ? view->profile->max_speed
                : std::min(frame.base_max_speed, view->profile->max_speed);
            if (frame.leader == invalid_entity_id) frame.leader = member; // FM-10: the first live craft leads
            craft_squadron.try_emplace(craft_squadron.end(), member, squadron.container);
        }
        const auto* leader = craft_view(frame.leader);
        if (state.formation && state.formation->base_target != invalid_entity_id
            && live_unit(moving, state.formation->base_target) == nullptr) {
            // WMV-18: losing the coordinator's object destination converts the base
            // to a position; it does not destroy a populated formation. Use the
            // accepted path end, or the team's current centre when no path remains.
            auto& formation = *state.formation;
            const auto lost_base = formation.base_target;
            if (const auto* team = live_unit(moving, squadron.container))
                formation.base_position = team->state.position;
            if (state.attack_path && state.attack_path->target == lost_base && !state.attack_path->stack.empty()
                && !state.attack_path->stack.back().nodes.empty())
                formation.base_position = state.attack_path->stack.back().nodes.back();
            formation.base_target = invalid_entity_id;
        }
        // WMV-18: completion does not remove a populated position formation. A space
        // team's attack override inherits completed-base history and initializes as done.
        if (state.formation && state.formation->attack_override && state.formation->has_reached_done
            && !state.formation->returning) {
            // FD-09: a diversion whose target is gone has not arrived; the next find keeps the point.
            const auto* target = live_unit(moving, state.formation->attack_target);
            const auto* team = live_unit(moving, squadron.container);
            state.formation->complete = state.formation->attack_target == invalid_entity_id
                || (target != nullptr && team != nullptr
                    && players_hostile(impl_->snapshot_players, team->state.owner, target->state.owner));
        }
        const math::Fixed layer_z = leader != nullptr ? leader->profile->layer_z : math::Fixed{};
        // FM-28 (debug build): a squadron a group order sent to escort a ship takes the group's order once that ship has
        // stopped (no path, no start waiting) or is gone; an attack whose target is gone becomes a stop where it is.
        if (state.mode == SquadronMode::escort && state.group_order) {
            const auto* escorted = live_unit(moving, state.escorted);
            const bool underway = escorted != nullptr
                && ((escorted->motion && escorted->motion->kind == MotionKind::path) || escorted->formation.has_value());
            if (!underway) {
                const auto order = *state.group_order;
                const auto* team = live_unit(moving, squadron.container);
                const auto from = team != nullptr ? team->state.position : leader != nullptr ? leader->position : state.anchor;
                if (!order.attack) apply_squadron_order(state, MovePayload{order.destination}, from, squadron_table, impl_->map_box);
                else if (live_unit(moving, order.target) != nullptr)
                    apply_squadron_order(state, AttackPayload{order.target, order.hardpoint}, from, squadron_table);
                else apply_squadron_order(state, StopPayload{}, from, squadron_table);
            }
        }
        if (state.formation && state.formation->wait && leader != nullptr) {
            const auto& flight = state.formation->flight;
            if (still_waits(state) || (flight && std::any_of(waiting.begin(), waiting.end(),
                    [&](const SquadronFlight& other) { return other.same(*flight); }))) {
                auto flown = hold_before_return(squadron.container, state, frame, *leader);
                if (!flown) return flown;
                squadron_frames.emplace_hint(squadron_frames.end(), squadron.container, std::move(frame));
                continue;
            }
            let_go(squadron.container, state);
            return_from_diversion(state, leader->position, layer_z);
        }
        // FM-25 (#687, walk 1 WSQ-02, WSQ-49): a squadron on a move or with a target gives its idle
        // cell up.
        if (state.idle_cell && (state.mode == SquadronMode::move || state.target != invalid_entity_id)) {
            state.idle_cell.reset();
        }
        // FT-08: a target admitted on the way back is a diversion of the same hold.
        if (state.formation && state.formation->returning && state.formation->attack_target != invalid_entity_id) {
            state.formation->returning = false;
            state.mode = SquadronMode::idle;
            state.move_origin = {};
        }
        // FO-02 (#424): a move ends once the leader passes the line through the destination
        // square to the move (FoC's path-end half plane); the squadron then holds the destination,
        // or the idle cell it claims there (FM-24).
        if (state.mode == SquadronMode::move && leader != nullptr
            && squadron_move_arrived(state.move_origin, state.anchor, leader->position)) {
            const auto* ordered = live_unit(moving, squadron.container);
            const bool seeking = ordered != nullptr && seeks_lost_target(ordered->state.order, state);
            state.mode = SquadronMode::idle;
            state.move_origin = {};
            state.lane.reset();
            // FO-03 (FD-09): a flight to a lost target's last seen place ends under the leader, not at the place.
            if (seeking) {
                release_squadron_target(squadron.container, state, ordered->state.order.target);
                state.anchor = {math::Fixed::from_raw(leader->position.x.raw() + leader->state.velocity.x.raw()),
                    math::Fixed::from_raw(leader->position.y.raw() + leader->state.velocity.y.raw()), layer_z};
            }
            claim_idle(squadron.container, state, state.anchor);
            if (state.formation) {
                state.formation->complete = true;
                state.formation->has_reached_done = true;
                state.formation->returning = false;
            }
        }
        // FL-07: an escort holds its carrier's position at the craft's layer height. FO-05,
        // FO-06: a guard or attack-move of a unit ends with it, and the squadron holds there.
        if (state.mode == SquadronMode::escort) {
            if (const auto* escorted = live_unit(moving, state.escorted)) {
                const math::Vec3 carrier{escorted->state.position.x, escorted->state.position.y, layer_z};
                // FM-24 (#687, project): FoC's escort is a move to the unit that ends in an idle cell
                // (walk 1, FM-21). The remake's escort claims a cell around the unit once its leader
                // is within a cell's size of it, and gives the cell up when it takes a target or
                // the unit is more than a cell's size from the cell's point.
                if (state.idle_cell && !within_range(idle_cell_point(*state.idle_cell, layer_z, impl_->map_box), carrier, idle_reach, RangeMetric::planar)) {
                    state.idle_cell.reset();
                }
                if (!state.idle_cell && state.target == invalid_entity_id && leader != nullptr
                    && within_range(leader->position, carrier, idle_reach, RangeMetric::planar)) {
                    claim_idle(squadron.container, state, carrier);
                }
                // MV-51: a move to a unit is held to the move bounds like any other.
                if (!state.idle_cell) state.anchor = clamp_move_destination(carrier, impl_->map_box);
                // FM-20 (#6966): a guard order (not a launched escort, FM-21) flies the guarded unit's
                // point at its own speed; the near zone is half the craft's attack distance, at most
                // Space_Guard_Range, and caps the speed at twice the unit's maximum.
                if (state.diversion == SquadronDiversion::guard && leader != nullptr) {
                    if (const auto* profile = impl_->motion.find(escorted->state.type_id)) {
                        const auto half = math::Fixed::from_raw(leader->profile->attack_distance.raw() / 2);
                        frame.guard = GuardChase{std::min(half, impl_->motion.rules.guard_range),
                            math::Fixed::from_raw(profile->max_speed.raw() * 2)};
                    }
                }
            } else {
                state.mode = SquadronMode::idle;
                // WMV-18: retain escort provenance until its pending hold is done.
                // Replacement orders clear it; ordinary attack bases never set it.
                if (!state.formation || state.formation->complete || state.idle_cell)
                    state.escorted = invalid_entity_id;
                state.diversion = SquadronDiversion::idle;
            }
        }
        if (state.formation) {
            // WMV-17: the diverted attack-move's point goes on along the route while the squadron chases.
            auto& point = state.formation->route_point;
            const bool off_route = state.formation->attack_override && state.formation->attack_target != invalid_entity_id
                && state.diversion == SquadronDiversion::attack_move && state.mode != SquadronMode::idle;
            if (!off_route) {
                point.reset();
            } else if (!point) {
                const auto* team = live_unit(moving, squadron.container);
                point = team != nullptr ? team->state.position : leader != nullptr ? leader->position : state.anchor;
            } else {
                auto next = step_toward(*point, state.anchor, frame.base_max_speed);
                if (!next) return core::Result<void>::failure(next.error());
                point = next.value();
            }
        }
        // A guard or attack-move of a live unit (a launched escort has no diversion; a lost unit turned idle above).
        frame.escorting = state.mode == SquadronMode::escort && state.diversion != SquadronDiversion::idle;
        frame.hold = state.anchor;
        frame.moving = state.mode == SquadronMode::move;
        // FO-01: a squadron on a move does not scan. FO-05: on an attack-move it scans from its
        // leader all the way. FO-06: on a guard's way it scans once the leader is within
        // `Guard_Chase_Range` of the guarded point.
        frame.scans = !frame.moving || (state.formation && state.formation->returning);
        if (frame.moving && state.diversion == SquadronDiversion::attack_move) {
            frame.scans = true;
            frame.scan_from_leader = true;
        } else if (frame.moving && state.diversion == SquadronDiversion::guard && leader != nullptr
            && frame.profile != nullptr) {
            frame.scans = within_range(leader->position, state.anchor, frame.profile->guard_chase_range, RangeMetric::planar);
        }
        squadron_frames.emplace_hint(squadron_frames.end(), squadron.container, std::move(frame));
    }
    auto& craft_views = craft_prep_.value().craft_views.value();
    auto& craft_frames = craft_prep_.value().craft_frames;
    auto& craft_containers = craft_prep_.value().craft_containers;
    auto& unit_frames = craft_prep_.value().unit_frames;
    auto& unit_containers = craft_prep_.value().unit_containers;
    craft_frames.assign(craft_views.size(), nullptr);
    craft_containers.assign(craft_views.size(), invalid_entity_id);
    unit_frames.assign(moving.size(), nullptr);
    unit_containers.assign(moving.size(), invalid_entity_id);
    for (const auto& [container, frame] : squadron_frames) {
        for (const auto member : frame.live_roster) {
            const auto* view = craft_view(member);
            if (view == nullptr || view->profile == nullptr) continue;
            const auto cidx = static_cast<std::size_t>(view - craft_views.data());
            if (craft_frames[cidx] == nullptr) {
                craft_frames[cidx] = &frame;
                craft_containers[cidx] = container;
            }
            if (const auto* unit = live_unit(moving, member)) {
                const auto uidx = static_cast<std::size_t>(unit - moving.data());
                if (unit_frames[uidx] == nullptr) {
                    unit_frames[uidx] = &frame;
                    unit_containers[uidx] = container;
                }
            }
        }
    }
    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::prepare_formation_lanes(std::vector<LiveUnit>& moving, std::map<EntityId, SquadronFrame>& squadron_frames,
    const SquadronTable& squadron_table) {
    // FO-10, FO-11 (#599): the squadrons still on a group move fly their formation's path, each
    // steering toward its lane and keeping level with its row. Serial, per formation: every
    // member reads every other one's place (O(members^2), a few squadrons per formation).
    {
        std::map<EntityId, std::vector<EntityId>> formations;
        for (const auto& [container, frame] : squadron_frames) {
            const auto* leader = craft_view(frame.leader);
            // FT-08: a squadron still on its old path is not on its move's lane.
            const bool waits = frame.state->formation && frame.state->formation->wait;
            if (frame.moving && !waits && frame.state->lane && leader != nullptr && leader->profile != nullptr) {
                formations[frame.state->lane->formation].push_back(container);
            }
        }
        for (const auto& [formation, containers] : formations) {
            std::vector<LaneMember> members;
            members.reserve(containers.size());
            for (const auto container : containers) {
                const auto& frame = squadron_frames.at(container);
                const auto* leader = craft_view(frame.leader);
                const auto* unit = live_unit(moving, container);
                LaneMember member;
                member.position = unit != nullptr ? unit->state.position : leader->position;
                member.lane = *frame.state->lane;
                member.max_speed = leader->profile->max_speed;
                member.min_speed = formation_member_minimum(squadron_table, frame.profile, leader->profile->min_speed);
                // SMS-02: a team's own speed override, scaled and held to the speed interval like a ship's (SMS-01), is its
                // formation speed; zero stays zero.
                if (unit != nullptr && unit->script_view && unit->script_view->max_speed_override) {
                    const auto requested = *unit->script_view->max_speed_override;
                    const auto paced = math::multiply(requested, impl_->motion.rules.speed_multiplier);
                    member.max_speed = requested.raw() == 0 ? math::Fixed{}
                        : normalized_max_speed(paced ? paced.value() : math::Fixed::from_raw(INT64_MAX));
                    member.paced = true;
                }
                if (frame.profile != nullptr) {
                    // WMV-48: disabled engines scale the floor; ability and upgrade speed
                    // multipliers do not.
                    if (unit != nullptr && unit->durability && unit->durability->engines_disabled_until) {
                        auto minimum = math::multiply(member.min_speed, impl_->durability.rules.engines_disabled_speed);
                        if (!minimum) return core::Result<void>::failure(minimum.error());
                        member.min_speed = minimum.value();
                    }
                    // Use this member's existing movement modifier input, never a child's.
                    math::Fixed speed_factor = math::Fixed::from_raw(math::Fixed::scale);
                    if (unit != nullptr) {
                        speed_factor = math::multiply(impl_->ability_factor(*unit, AbilityModifier::speed),
                            math::Fixed::from_raw(math::Fixed::scale + unit->upgrade_bonuses[5].raw())).value();
                        speed_factor = math::multiply(speed_factor, impl_->retreat_pursue_factor(*unit)).value(); // WR-91
                        if (unit->durability && unit->durability->engines_disabled_until)
                            speed_factor = math::multiply(speed_factor, impl_->durability.rules.engines_disabled_speed).value();
                    }
                    auto deceleration = formation_member_deceleration(*frame.profile, frame.base_max_speed, speed_factor);
                    if (!deceleration) return core::Result<void>::failure(deceleration.error());
                    member.deceleration = deceleration.value();
                }
                members.push_back(member);
            }
            auto flights = formation_lane_flight(members, squadron_table.side_error_min, squadron_table.side_error_max);
            if (!flights) {
                return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
                    "tick " + std::to_string(tick) + " formation " + std::to_string(formation) + ": "
                        + flights.error().message));
            }
            for (std::size_t index = 0; index < containers.size(); ++index) {
                squadron_frames.at(containers[index]).lane = flights.value()[index];
            }
        }
    }

    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::prepare_attack_attachments(std::map<EntityId, SquadronFrame>& squadron_frames, std::vector<LiveUnit>& moving,
    auto& resolve_attack_point) {
    using AttackCohortKey = std::tuple<std::optional<CommandKey>, EntityId, EntityId>;
    std::map<AttackCohortKey, std::vector<SquadronFrame*>> cohorts;
    for (auto& [container, frame] : squadron_frames) {
        if (!frame.state->formation || frame.state->formation->attack_target == invalid_entity_id) continue;
        const auto* unit = live_unit(moving, container);
        const auto coordinator = unit != nullptr && unit->waypoints ? unit->waypoints->coordinator : std::nullopt;
        cohorts[{coordinator, coordinator ? invalid_entity_id : container, frame.state->formation->attack_target}].push_back(&frame);
    }
    std::vector<const std::vector<SquadronFrame*>*> attack_cohorts;
    for (const auto& [key, cohort] : cohorts) {
        static_cast<void>(key);
        attack_cohorts.push_back(&cohort);
    }
    std::vector<std::optional<core::Diagnostic>> attack_point_errors(attack_cohorts.size());
    if (!attack_cohorts.empty()) {
        const auto resolved = executor.execute_phase("squadron_attack_points", tick_partition_count,
            [&](const std::size_t partition) {
                const auto range = partition_range(partition, attack_cohorts.size());
                for (auto index = range.begin; index < range.end; ++index) {
                    const auto& cohort = *attack_cohorts[index];
                    const auto& first = *cohort.front();
                    const auto& destination = *first.state->formation;
                    const auto* target = live_unit(moving, destination.attack_target);
                    if (target == nullptr) continue;
                    auto point = resolve_attack_point(first, *target, destination.attack_hardpoint);
                    if (!point) { attack_point_errors[index] = point.error(); continue; }
                    for (auto* frame : cohort) {
                        frame->resolved_attack_target = destination.attack_target;
                        frame->target_position = point.value().first;
                        frame->attack_hardpoint = point.value().second;
                    }
                }
            });
        if (!resolved) return core::Result<void>::failure(resolved.error());
        for (auto& error : attack_point_errors)
            if (error) return core::Result<void>::failure(std::move(*error));
    }
    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::prepare_dogfight_cells(std::map<EntityId, SquadronFrame>& squadron_frames,
    detail::MapStage<SquadronState>& minds, std::vector<LiveUnit>& moving, const SquadronTable& squadron_table,
    auto& hostile_units, auto& squadron_of, auto& resolve_attack_point, auto& target_soft_radius,
    auto& search_cell) {
    // The squadrons' targets and dogfights (#457, FD-01 to FD-04, FD-09; foc-battle-world-ui
    // WU-25): serial in ascending container ID, the service order, since a squadron's cell and a
    // retaliation change what the squadrons after it see. O(squadrons) per frame with a short scan
    // of the joined squadrons each.
    std::vector<std::pair<CombatCell, std::uint32_t>> joined_cells;
    const auto add_joined_cell = [&](const CombatCell cell) {
        for (auto& [c, count] : joined_cells) {
            if (c == cell) { ++count; return; }
        }
        joined_cells.emplace_back(cell, 1U);
    };
    const auto remove_joined_cell = [&](const CombatCell cell) {
        for (std::size_t i = 0; i < joined_cells.size(); ++i) {
            if (joined_cells[i].first == cell) {
                if (--joined_cells[i].second == 0U) {
                    joined_cells[i] = joined_cells.back();
                    joined_cells.pop_back();
                }
                return;
            }
        }
    };
    for (const auto& [other_id, other_state] : minds) {
        static_cast<void>(other_id);
        if (other_state.joined && other_state.cell) add_joined_cell(*other_state.cell);
    }
    const auto fast_search_cell = [&](const math::Vec3& target) {
        const CombatCell centre = combat_cell_of(target, impl_->map_box);
        const auto is_joined = [&](const CombatCell cell) {
            for (const auto& [c, count] : joined_cells) {
                if (c == cell && count > 0U) return true;
            }
            return false;
        };
        CombatCell best_cell = centre;
        std::optional<math::detail::UInt192> best;
        for (std::int32_t y = centre.y - 1; y <= centre.y + 1; ++y) {
            for (std::int32_t x = centre.x - 1; x <= centre.x + 1; ++x) {
                const CombatCell cell{x, y};
                math::detail::UInt192 score = math::detail::from_u64(0);
                if (!is_joined(cell)) {
                    const auto point = combat_cell_point(cell, math::Fixed{}, impl_->map_box);
                    const auto dx = math::detail::unsigned_magnitude(point.x.raw() - target.x.raw());
                    const auto dy = math::detail::unsigned_magnitude(point.y.raw() - target.y.raw());
                    score = math::detail::multiply_u64(dx, dx);
                    static_cast<void>(math::detail::add_magnitude(score, math::detail::multiply_u64(dy, dy)));
                }
                if (!best || math::detail::compare(score, *best) < 0) {
                    best = score;
                    best_cell = cell;
                }
            }
        }
        return best_cell;
    };
    static_cast<void>(search_cell);
    for (auto& [container, frame] : squadron_frames) {
        auto& state = minds.at(container);
        const bool had_joined = state.joined && state.cell.has_value();
        const CombatCell prev_cell = had_joined ? *state.cell : CombatCell{};
        struct JoinedSync {
            const SquadronState& st;
            bool was;
            CombatCell prev;
            const decltype(add_joined_cell)& add;
            const decltype(remove_joined_cell)& remove;
            ~JoinedSync() {
                const bool now = st.joined && st.cell.has_value();
                if (was && (!now || !(*st.cell == prev))) remove(prev);
                if (now && (!was || !(*st.cell == prev))) add(*st.cell);
            }
        } sync_joined{state, had_joined, prev_cell, add_joined_cell, remove_joined_cell};
        const auto* leader = craft_view(frame.leader);
        const bool waited = state.formation && state.formation->wait;
        // FD-09: a dead target gives way to the first enemy squadron joined in the recorded cell,
        // else combat ends.
        if (state.target != invalid_entity_id && !hostile_units(container, state.target)) {
            EntityId next = invalid_entity_id;
            if (state.cell) {
                for (const auto& [other, other_state] : minds) {
                    if (other_state.joined && other_state.cell == state.cell && hostile_units(container, other)) {
                        next = other;
                        break;
                    }
                }
            }
            const auto previous = state.target;
            const bool diverted = state.formation && state.formation->attack_override
                && state.formation->attack_target == previous;
            state.target = next;
            state.target_hardpoint = attack_hull; // #531: the dogfight's own target names no hardpoint
            state.approach = next != invalid_entity_id || (waited && state.approach);
            // FT-05, WSQ-47: hand a squadron's new target to its craft, or take the old
            // one back.
            hand_target(container, previous, next);
            // FD-09: combat ends: the squadron leaves its cell. From a diversion it goes back to its
            // destination; from an ordered attack it holds where its leader will be this frame at its layer
            // height, or, left without a target, the idle cell it claims there (FM-24, walk 1 WSQ-14).
            if (next == invalid_entity_id) end_combat(container, state, leader, diverted);
        }
        if (state.formation && state.formation->attack_override && leader != nullptr
            && state.formation->attack_target != invalid_entity_id && state.formation->attack_target != state.target
            && !hostile_units(container, state.formation->attack_target)) {
            start_return_wait(state, *leader);
        }
        if (!waited && state.formation && state.formation->wait && leader != nullptr) {
            auto flown = hold_before_return(container, state, frame, *leader);
            if (!flown) return flown;
        }
        // WDF-03: a shared find can be refused by the movement formation.
        const auto attack_target = state.formation ? state.formation->attack_target : invalid_entity_id;
        const auto* target = live_unit(moving, attack_target);
        if (target == nullptr) {
            state.cell.reset();
            state.joined = false;
            continue;
        }
        frame.attacking = true;
        if (frame.resolved_attack_target != attack_target || !frame.attack_hardpoint) {
            // FD-04/09 can divert this or a later team during the ordered cell commit.
            // Re-resolve only those sparse retargets; never publish an old target's point/index.
            auto point = resolve_attack_point(frame, *target, state.formation->attack_hardpoint);
            if (!point) return core::Result<void>::failure(point.error());
            frame.resolved_attack_target = attack_target;
            frame.target_position = point.value().first;
            frame.attack_hardpoint = point.value().second;
        }
        state.formation->attack_hardpoint = *frame.attack_hardpoint;
        auto radius = target_soft_radius(attack_target, *target);
        if (!radius) return core::Result<void>::failure(radius.error());
        frame.target_radius = radius.value();
        // FA-06, WSQ-18: only a team is fought as a squadron (dogfight, FD-01; #424, project: its container counts as
        // craft). A craft without a team (WSQ-05: its own only member, no Create_Team) gets a ship's runs, as any
        // other target does, also in a shared cell.
        const EntityId target_squadron = squadron_of(attack_target);
        const auto theirs = target_squadron != invalid_entity_id ? minds.find(target_squadron) : minds.end();
        const auto* their_profile = theirs != minds.end() ? squadron_table.find_squadron(theirs->second.squadron_type) : nullptr;
        const bool teamless_target = their_profile != nullptr && their_profile->teamless();
        frame.target_craft = target_squadron != invalid_entity_id && !teamless_target;
        // FA-01: whether the leader is within the strafe reach plus the target's radius (planar).
        bool in_reach = false;
        if (leader != nullptr) {
            in_reach = within_range(leader->position, frame.target_position,
                math::Fixed::from_raw(std::max<std::int64_t>(0, leader->profile->strafe_distance.raw() + frame.target_radius.raw())),
                RangeMetric::planar);
        }
        // FD-01: a squadron fights a squadron in the combat grid while its leader is within reach or
        // while it records its target's cell; otherwise it leaves its cell (WU-25).
        const bool sharing = theirs != minds.end() && state.cell && theirs->second.cell && *state.cell == *theirs->second.cell;
        // FC-74/FSC-74: range or a shared recorded cell clears all approach
        // trackers independently of geometrical segment completion.
        squadron_attack_combat_boundary(state, in_reach, sharing);
        frame.approach = state.approach;
        if (state.attack_path && leader != nullptr) {
            const auto* centre = live_unit(moving, container);
            auto flight = squadron_attack_flight(*state.attack_path, frame.leader,
                centre != nullptr ? centre->state.position : leader->position,
                leader->profile->max_speed, squadron_table.side_error_min, squadron_table.side_error_max);
            if (!flight) return core::Result<void>::failure(flight.error());
            frame.attack_lane = flight.value();
        }

        if (theirs == minds.end() || leader == nullptr || (!sharing && !in_reach) || teamless_target) {
            state.cell.reset();
            state.joined = false;
            continue;
        }
        if (!theirs->second.cell) {
            // FD-02: the target records no cell: record the searched one without joining it.
            state.cell = fast_search_cell(target->state.position);
            state.joined = false;
            frame.dogfight = DogfightFlight::find_cell;
            continue;
        }
        // FD-03: join the target's cell.
        const CombatCell cell = *theirs->second.cell;
        state.cell = cell;
        state.joined = true;
        frame.dogfight = DogfightFlight::cell;
        frame.cell = cell;
        // FD-04: once a craft is near the cell point, a target squadron that is not on a move, has
        // no squadron target and is not using its team ability (ION_CANNON_SHOT, #740) turns on
        // this squadron.
        auto& other = minds.at(theirs->first);
        const auto* their_container = live_unit(moving, theirs->first);
        const auto* their_shot = their_container != nullptr ? impl_->ion_slot(*their_container) : nullptr;
        if (their_shot != nullptr && their_shot->active) continue;
        const auto* lucky = their_container ? impl_->lucky_slot(*their_container) : nullptr;
        if (lucky && lucky->active) continue;
        bool near = false;
        for (const auto member : frame.live_roster) {
            const auto* view = craft_view(member);
            if (view != nullptr && within_combat_cell_reach(view->position, cell, impl_->map_box)) {
                near = true;
                break;
            }
        }
        if (near && other.mode != SquadronMode::move && squadron_of(other.target) == invalid_entity_id) {
            const auto previous = other.target;
            other.target = container;
            other.target_hardpoint = attack_hull;
            other.approach = true;
            hand_target(target_squadron, previous, container);
        }
    }

    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::prepare_chase_pairs(std::vector<CraftView>& craft_views, std::map<EntityId, EntityId>& craft_squadron,
    std::map<EntityId, SquadronFrame>& squadron_frames, detail::MapStage<SquadronState>& minds, auto& team_of,
    auto& hostile_units) {
    // Chase pairing (#457, FD-05, FD-06). A run-out chase timer clears the chase, and a chased craft
    // that died is dropped (its timer runs on). Then every craft of a squadron fighting in a cell,
    // near the cell point and with its timer run out, looks for a craft to chase among the enemy
    // squadrons joined in its cell, in the cell's order (ascending container ID) and team order.
    // Workers list each such craft's followable candidates from the start-of-frame flight into
    // its own slot; the serial commit, in the object service rank (FD-25: last-created craft
    // first, as the targeting tails commit), gives each craft its first candidate whose timer has
    // run out and restarts both timers, so a craft is chased by one other at a time and a chased
    // craft neither chases nor is taken for ten seconds.
    const auto frame_number = tick + 1;
    const auto& craft_frames = craft_prep_.value().craft_frames;
    const auto& craft_containers = craft_prep_.value().craft_containers;
    static_cast<void>(craft_squadron);
    static_cast<void>(squadron_frames);
    std::vector<std::size_t> scanners;
    for (std::size_t index = 0; index < craft_views.size(); ++index) {
        auto& flight = craft_views[index].state;
        if (flight.chase_until != 0 && frame_number >= flight.chase_until) {
            flight.chase = invalid_entity_id;
            flight.chase_until = 0;
        }
        if (flight.chase != invalid_entity_id
            && (craft_view(flight.chase) == nullptr || !hostile_units(craft_views[index].id, flight.chase))) {
            flight.chase = invalid_entity_id;
        }
        const auto* frame = craft_frames[index];
        if (frame != nullptr && frame->dogfight == DogfightFlight::cell && flight.chase_until == 0
            && within_combat_cell_reach(craft_views[index].position, frame->cell, impl_->map_box)) {
            scanners.push_back(index);
        }
    }
    auto& dogfight_cone_tests = craft_prep_.value().dogfight_cone_tests.emplace(0);
    if (!scanners.empty()) {
        // #893: one ordered merge into the shared read-only index, after cell joins
        // and timer expiry. This O(roster) construction replaces a scan per craft.
        std::vector<ChaseCandidate> chase_rows;
        chase_rows.reserve(craft_views.size());
        for (const auto& squadron : impl_->squadrons) {
            const auto mind = minds.find(squadron.container);
            if (mind == minds.end() || !mind->second.joined || !mind->second.cell) continue;
            const auto team = team_of(squadron.container);
            if (!team) continue;
            for (const auto member : mind->second.roster) {
                if (const auto* view = craft_view(member)) chase_rows.push_back({*mind->second.cell, *team, view});
            }
        }
        const ChaseCandidateIndex chase_index(std::move(chase_rows));
        auto& candidates = impl_->chase_candidates;
        if (candidates.size() < scanners.size()) candidates.resize(scanners.size());
        std::vector<std::optional<core::Diagnostic>> chase_errors(scanners.size());
        std::vector<std::uint64_t> cone_tests(scanners.size());
        const auto listed = executor.execute_phase("dogfight-chases", tick_partition_count, [&](const std::size_t partition) {
            auto& scratch = impl_->chase_scratch[partition];
            const auto range = partition_range(partition, scanners.size());
            for (auto index = range.begin; index < range.end; ++index) {
                candidates[index].clear();
                const auto cidx = scanners[index];
                const auto& self = craft_views[cidx];
                const auto& cell = craft_frames[cidx]->cell;
                const auto own = craft_containers[cidx];
                const auto own_team = team_of(own);
                if (!own_team) continue;
                for (const auto* view : chase_index.query(self, cell, *own_team, scratch)) {
                    if (!hostile_units(self.id, view->id)) continue;
                    math::Fixed yaw;
                    math::Fixed pitch;
                    ++cone_tests[index];
                    auto follows = in_follow_cone(self, view->position, yaw, pitch);
                    if (!follows) {
                        chase_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                            "tick " + std::to_string(tick) + ": " + follows.error().message);
                        break;
                    }
                    if (follows.value()) candidates[index].push_back(view->id);
                }
            }
        });
        if (!listed) {
            return core::Result<void>::failure(listed.error());
        }
        for (auto& error : chase_errors) {
            if (error) {
                return core::Result<void>::failure(std::move(*error));
            }
        }
        for (const auto tests : cone_tests) dogfight_cone_tests += tests;
        claim_chases(craft_views, scanners, std::span(candidates).first(scanners.size()), frame_number);
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::prepare_craft() {
    if (impl_->setup.domain != BattleDomain::space) {
        craft_prep_.emplace();
        craft_prep_->minds.emplace(impl_->minds);
        craft_prep_->craft_views.emplace();
        craft_prep_->squadron_frames.emplace();
        craft_prep_->craft_squadron.emplace();
        craft_prep_->dogfight_cone_tests.emplace(0);
        return core::Result<void>::success();
    }
    auto& moving = gather_.value().moving.value();
    auto& gathered_crafts = gather_.value().gathered_crafts.value();
    const auto& squadron_table = impl_->motion.squadrons;
    // Craft phase inputs (#75): the start-of-tick flight of every squadron craft, and per squadron
    // its leader and order. Built serially like the combat world: an index over the craft and one
    // entry per squadron, which the workers only read.
    mark("craft_views_minds", true);
    craft_prep_.emplace();
    auto& minds = craft_prep_.value().minds.emplace(impl_->minds);
    auto& craft_views = craft_prep_.value().craft_views.emplace();
    craft_views.reserve(impl_->crafts.size());
    auto trig_it = impl_->craft_trig.begin();
    for (auto& craft : gathered_crafts) {
        if (!craft) continue;
        // Scratch map insertion is ordered and serial; later craft partitions own one cache each.
        while (trig_it != impl_->craft_trig.end() && trig_it->first < craft->id) ++trig_it;
        if (trig_it == impl_->craft_trig.end() || trig_it->first != craft->id) {
            trig_it = impl_->craft_trig.emplace_hint(trig_it, craft->id, math::TrigCache{});
        }
        craft->trig_cache = &trig_it->second;
        craft_views.push_back(*craft);
    }
    mark("craft_views_minds", false);
    // FM-24 (#687, walk 1 WSQ-09): a squadron reverting to idle at `desired` keeps the idle cell it
    // holds, else claims one and holds its point; with none free it holds `desired`. Serial, in
    // ascending container ID, since a claim changes what the next one sees.
    const auto idle_reach = math::Fixed::from_raw(idle_cell_size * math::Fixed::scale);
    auto& squadron_frames = craft_prep_.value().squadron_frames.emplace();
    auto& craft_squadron = craft_prep_.value().craft_squadron.emplace();
    if (auto result = prepare_squadron_frames(minds, squadron_frames, craft_squadron, squadron_table, moving, idle_reach); !result) return result;
    if (auto result = prepare_formation_lanes(moving, squadron_frames, squadron_table); !result) return result;
    // #457: the squadron behind a target: the target itself when it is a team container, else
    // the squadron of a craft (FO-04). Zero for any other unit.
    // FO-04: only teams missing a frame need the fallback membership scan.
    // A ship target is usually a miss. Avoid walking every active squadron for it.
    std::vector<const Squadron*> without_frames;
    if (squadron_frames.size() != impl_->squadrons.size()) {
        for (const auto& squadron : impl_->squadrons)
            if (!squadron_frames.contains(squadron.container)) without_frames.push_back(&squadron);
    }
    const auto squadron_of = [&](const EntityId target) -> EntityId {
        if (target == invalid_entity_id) return invalid_entity_id;
        if (squadron_frames.contains(target)) return target;
        if (const auto own = craft_squadron.find(target); own != craft_squadron.end()) return own->second;
        for (const auto* squadron : without_frames)
            if (squadron->container == target) return target;
        for (const auto* squadron : without_frames)
            if (std::binary_search(squadron->members.begin(), squadron->members.end(), target))
                return squadron->container;
        return invalid_entity_id;
    };
    const auto team_of = [&](const EntityId id) -> std::optional<TeamId> {
        const auto* unit = live_unit(moving, id);
        if (unit == nullptr) return std::nullopt;
        return impl_->teams.at(unit->state.owner);
    };
    const auto hostile_units = [&](const EntityId owner, const EntityId target) {
        const auto* source = live_unit(moving, owner);
        const auto* recipient = live_unit(moving, target);
        return source != nullptr && recipient != nullptr
            && players_hostile(impl_->snapshot_players, source->state.owner, recipient->state.owner);
    };
    // WU-25a: the cell a dogfight around `target` settles on.
    const auto search_cell = [&](const math::Vec3& target) {
        const CombatCell centre = combat_cell_of(target, impl_->map_box);
        const auto joined = [&](const CombatCell cell) {
            return std::any_of(minds.begin(), minds.end(),
                [&](const auto& entry) { return entry.second.joined && entry.second.cell == cell; });
        };
        CombatCell best_cell = centre;
        std::optional<math::detail::UInt192> best;
        for (std::int32_t y = centre.y - 1; y <= centre.y + 1; ++y) {
            for (std::int32_t x = centre.x - 1; x <= centre.x + 1; ++x) {
                const CombatCell cell{x, y};
                math::detail::UInt192 score = math::detail::from_u64(0);
                if (!joined(cell)) {
                    const auto point = combat_cell_point(cell, math::Fixed{}, impl_->map_box);
                    const auto dx = math::detail::unsigned_magnitude(point.x.raw() - target.x.raw());
                    const auto dy = math::detail::unsigned_magnitude(point.y.raw() - target.y.raw());
                    score = math::detail::multiply_u64(dx, dx);
                    static_cast<void>(math::detail::add_magnitude(score, math::detail::multiply_u64(dy, dy)));
                }
                if (!best || math::detail::compare(score, *best) < 0) {
                    best = score;
                    best_cell = cell;
                }
            }
        }
        return best_cell;
    };
    // WSQ-15, WWP-21 (#739): the target's soft radius as the combat world gives it: a squadron's
    // team container in a formation has its ideal team box's radius; anything else, craft and
    // unformed containers included, its type's.
    std::vector<std::optional<TypeId>> roster_types; // serial cell commit scratch
    const auto target_soft_radius = [&](const EntityId id, const LiveUnit& target) -> core::Result<math::Fixed> {
        if (const auto team = squadron_frames.find(id); team != squadron_frames.end() && team->second.state->formation
            && team->second.profile != nullptr) {
            const auto& roster = team->second.live_roster;
            if (!(roster.size() == 1 && roster.front() == id)) {
                auto& types = roster_types;
                types.clear();
                types.reserve(roster.size());
                for (const auto member : roster) {
                    const auto* unit = live_unit(moving, member);
                    types.push_back(unit != nullptr ? std::optional<TypeId>{unit->state.type_id} : std::nullopt);
                }
                auto box = detail::formation_target_footprint(impl_->combat, &impl_->motion, types, *team->second.profile);
                if (!box) return core::Result<math::Fixed>::failure(box.error());
                return core::Result<math::Fixed>::success(box.value().radius);
            }
        }
        return core::Result<math::Fixed>::success(detail::type_soft_radius(impl_->combat, &impl_->motion, target.state.type_id));
    };
    // WSQ-15/18: one retained attachment per command coordinator and active target.
    // Independent or autonomous singleton teams retain their own destination.
    using AttackPoint = std::pair<math::Vec3, std::uint32_t>;
    const auto resolve_attack_point = [&](const SquadronFrame& frame, const LiveUnit& target,
        const std::uint32_t retained) -> core::Result<AttackPoint> {
        auto transform = unit_transform(target); // immutable, also before a placement cache exists
        if (!transform) return core::Result<AttackPoint>::failure(transform.error());
        detail::CombatUnit geometry;
        geometry.position = target.state.position;
        geometry.transform = transform.value();
        geometry.profile = impl_->combat.find_target_type(target.state.type_id);
        geometry.durability_profile = impl_->health_profile(target);
        geometry.durability = target.durability ? &*target.durability : nullptr;
        const auto* chosen = detail::standing_hardpoint(geometry, retained);
        if (chosen == nullptr) {
            if (const auto* leader = live_unit(moving, frame.leader))
                chosen = detail::best_hardpoint(&impl_->combat, impl_->combat.find(leader->state.type_id),
                    geometry, leader->state.position, leader->script_view ? leader->script_view->targeting_set : std::nullopt);
        }
        if (chosen == nullptr) return core::Result<AttackPoint>::success({target.state.position, attack_hull});
        auto point = math::transform_point(geometry.transform, chosen->position);
        if (!point) return core::Result<AttackPoint>::failure(point.error());
        return core::Result<AttackPoint>::success({point.value(), chosen->hardpoint});
    };
    if (auto result = prepare_attack_attachments(squadron_frames, moving, resolve_attack_point); !result) return result;
    if (auto result = prepare_dogfight_cells(squadron_frames, minds, moving, squadron_table, hostile_units, squadron_of, resolve_attack_point, target_soft_radius, search_cell); !result) return result;
    if (auto result = prepare_chase_pairs(craft_views, craft_squadron, squadron_frames, minds, team_of, hostile_units); !result) return result;
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::movement() {
    auto& tick_work = gather_.value().tick_work.value();
    auto& movement_builds = gather_.value().movement_builds.value();
    auto& moving = gather_.value().moving.value();
    const auto& starts = gather_.value().starts.value();
    const auto& craft_views = craft_prep_.value().craft_views.value();
    const auto& squadron_frames = craft_prep_.value().squadron_frames.value();
    const auto& unit_frames = craft_prep_.value().unit_frames;
    const auto& unit_containers = craft_prep_.value().unit_containers;
    const bool has_arrivals = !impl_->arrivals.empty();
    const bool has_departures = !impl_->departures.empty();
    // FD-10: the ships and static objects craft steer around, ascending ID, at the start of the frame.
    auto& obstacles = impl_->craft_obstacles;
    obstacles.clear();
    std::array<CraftAvoidanceWork, tick_partition_count> avoidance_work{};
    if (!craft_views.empty()) {
        obstacles.reserve(moving.size());
        for (const auto& unit : moving) {
            const auto* footprint = impl_->motion.footprint(unit.state.type_id);
            if (footprint == nullptr || footprint->layer == SpaceLayer::none
                || craft_view(unit.state.entity_id) != nullptr || squadron_frames.contains(unit.state.entity_id)) {
                continue;
            }
            // WHZ-08: fighters avoid ordinary objects and solid asteroids, excluding volumes.
            const auto category = tracking_category(*footprint, false);
            if ((category & (collision_field | collision_storm | collision_nebula)) != 0) continue;
            const auto* geometry = impl_->combat.find_avoidance_type(unit.state.type_id);
            if (geometry == nullptr) continue;
            const bool footprint_sphere = footprint->impassable_asteroid
                && !geometry->model_collision_box && geometry->meshes.empty();
            if (!footprint_sphere && !geometry->model_collision_box && geometry->meshes.empty()) continue;
            const auto radius = std::max(footprint->radius, geometry->model_collision_radius);
            if (radius.raw() <= 0) continue;
            const auto transform = unit_transform(unit);
            if (!transform) return core::Result<void>::failure(transform.error());
            const auto* health = unit.durability ? &*unit.durability : nullptr;
            obstacles.push_back({unit.state.entity_id, unit.state.position,
                radius, geometry, transform.value(),
                impl_->health_profile(unit), health, footprint_sphere});
        }
    }

    movement_.emplace();
    auto& craft_steps = movement_.value().craft_steps.emplace(moving.size());
    std::vector<std::optional<core::Diagnostic>> move_errors(moving.size());
    std::vector<std::vector<std::pair<EntityId, math::Vec3>>> released_teams(tick_partition_count);
    const auto moved = executor.execute_phase("movement", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, moving.size());
        for (auto index = range.begin; index < range.end; ++index) {
            core::tick_profile::JobScope owner_job("job.movement", moving[index].state.entity_id, nullptr, moving[index].state.type_id);
            auto& unit = moving[index];
            if (impl_->retreat_holds(unit.state.entity_id)) {
                // WR-90 (#8368): during the countdown a roster ship keeps only its turn in place (planned at the click,
                // speed 0, no translation); everything else is cleared as before, and the escape phase clears it too.
                if (impl_->retreat_state.phase == RetreatPhase::countdown && unit.motion
                    && unit.motion->kind == MotionKind::turn) {
                    unit.state.order = {}; unit.formation.reset(); unit.approach.reset();
                    auto advanced = advance(unit, impl_->motion.find(unit.state.type_id), tick + 1);
                    if (!advanced) {
                        move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                            "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id)
                                + ": " + advanced.error().message);
                    }
                    unit.speed = {};
                    continue;
                }
                unit.state.order = {}; if (unit.motion) unit.motion->kind = MotionKind::none;
                unit.speed = {}; unit.formation.reset(); unit.approach.reset();
                continue;
            }
            if (unit.arrival_vulnerable_until && tick + 1 >= *unit.arrival_vulnerable_until) {
                unit.arrival_vulnerable_until.reset();
            }
            // #530 PU-35: an arriving unit flies its arrival lane, not its locomotor.
            if (has_arrivals) {
                if (const auto arriving = impl_->arrivals.find(unit.state.entity_id); arriving != impl_->arrivals.end()) {
                    auto next = arriving->second;
                    // OA-05: a held arrival (not a scripted one) keeps its frame until the release.
                    if (next.scripted || !impl_->arrivals_held()) {
                        advance_arrival(next);
                        next.frame = std::min(next.frame, arrival_frames);
                    }
                    auto placed = arrival_position(next);
                    if (!placed) {
                        move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                            "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id) + ": "
                                + placed.error().message);
                        continue;
                    }
                    unit.state.position = placed.value();
                    continue;
                }
            }
            // TL-22: a departing unit flies straight on along its facing, at its faction's step.
            if (has_departures && impl_->departures.contains(unit.state.entity_id)) {
                if (auto flown = impl_->departure_step(unit.state); flown) unit.state.position = flown.value();
                else move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                    "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id) + ": " + flown.error().message);
                unit.speed = {};
                continue;
            }
            const auto* const unit_frame = index < unit_frames.size() ? unit_frames[index] : nullptr;
            const auto unit_container = unit_frame != nullptr ? unit_containers[index] : invalid_entity_id;
            // WR-90: hold craft throughout the countdown, preserving any turn planned at the click.
            if (unit_frame != nullptr && impl_->retreat_state.phase == RetreatPhase::countdown
                && impl_->retreat_holds(unit_container)) {
                const auto* self = craft_view(unit.state.entity_id);
                if (unit.motion && unit.motion->kind == MotionKind::turn && self != nullptr && self->profile != nullptr) {
                    const auto craft_profile = craft_turn_profile(*self->profile);
                    auto advanced = advance(unit, &craft_profile, tick + 1);
                    if (!advanced) {
                        move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                            "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id)
                                + ": " + advanced.error().message);
                    }
                }
                unit.speed = {};
                continue;
            }
            if (unit.suspended_locomotor) {
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), unit.state.entity_id,
                    [](const auto& row, const EntityId id) { return row.container < id; });
                if (group != impl_->squadrons.end() && group->container == unit.state.entity_id) {
                    const bool member_held = std::any_of(group->members.begin(), group->members.end(), [&](const EntityId id) {
                        const auto handle = impl_->handles.find(id);
                        return handle != impl_->handles.end() && impl_->registry.all_of<SuspendedLocomotor>(handle->second);
                    });
                    if (!member_held) {
                        unit.suspended_locomotor = false;
                        unit.state.order = {};
                        if (unit.motion) *unit.motion = MotionState{};
                        unit.speed = {};
                        unit.formation.reset();
                        released_teams[partition].emplace_back(unit.state.entity_id, unit.state.position);
                        continue;
                    }
                }
                // Motion plans use absolute frames. Move their clock with the hold so that the
                // next sample resumes at the same point, while orders can still replace the plan.
                if (unit.motion && unit.motion->kind != MotionKind::none) {
                    bool valid = unit.motion->start_tick != std::numeric_limits<std::uint64_t>::max();
                    if (valid) ++unit.motion->start_tick;
                    for (auto& node : unit.motion->nodes) {
                        math::Fixed shifted;
                        if (!math::try_add(node.frame, math::Fixed::from_raw(math::Fixed::scale), shifted)) { valid = false; break; }
                        node.frame = shifted;
                    }
                    if (!valid) move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                        "suspended locomotor path frame overflow");
                }
                continue;
            }
            // WIN-02, WMS-02: a queued formation plan cannot bypass the deployment lock.
            if (unit.abilities && ability_movement_disabled(*impl_->abilities.find(unit.state.type_id), *unit.abilities)) {
                if (unit.motion) unit.motion = MotionState{};
                unit.speed = math::Fixed{};
                continue;
            }
            if (unit_frame != nullptr) {
                // FM-01: a squadron craft flies by the fighter locomotor from the copied inputs.
                const auto& frame = *unit_frame;
                CraftFrame inputs;
                inputs.self = craft_view(unit.state.entity_id);
                inputs.leader = craft_view(frame.leader);
                inputs.own_offset = roster_offset(frame, unit.state.entity_id);
                inputs.leader_offset = roster_offset(frame, frame.leader);
                inputs.formation_tolerance = frame.profile != nullptr ? frame.profile->formation_tolerance : math::Fixed{};
                inputs.attacking = frame.attacking;
                inputs.target_position = frame.target_position;
                inputs.target_radius = frame.target_radius;
                inputs.target_craft = frame.target_craft;
                inputs.approach = frame.approach;
                inputs.attack_lane = frame.attack_lane;
                inputs.hold = frame.hold;
                // WSQ-05: a solo craft (its own whole container) has no team parent. That idle service does not run while an order makes it
                // escort a unit (a guard or attack-move, FM-28 included): it flies to the unit like a squadron.
                // WSQ-05a: one that authors Create_Team has a team of one and idles as a squadron.
                inputs.teamless = !frame.escorting && frame.profile != nullptr && frame.profile->teamless();
                // WSQ-05: off the map (MV-52) a teamless craft idles toward a stop.
                inputs.idle_speed = on_map(unit.state.position.x, unit.state.position.y, impl_->map_box.move_bounds)
                    ? impl_->motion.squadrons.space_idle_speed : math::Fixed{};
                inputs.guard = frame.guard;
                inputs.speed_factor = math::multiply(impl_->ability_factor(unit, AbilityModifier::speed),
                    math::Fixed::from_raw(math::Fixed::scale + unit.upgrade_bonuses[5].raw())).value();
                inputs.speed_factor = math::multiply(inputs.speed_factor, impl_->retreat_pursue_factor(unit)).value(); // WR-91
                if (unit.durability && unit.durability->engines_disabled_until) {
                    inputs.speed_factor = math::multiply(inputs.speed_factor, impl_->durability.rules.engines_disabled_speed).value();
                }
                inputs.moving = frame.moving;
                inputs.lane = frame.lane;
                inputs.dogfight = frame.dogfight;
                inputs.cell = frame.cell;
                inputs.box = impl_->map_box;
                if (inputs.self->state.chase_until != 0) inputs.chase = craft_view(inputs.self->state.chase);
                inputs.obstacles = obstacles;
                inputs.avoidance_work = &avoidance_work[partition];
                inputs.trig_cache = inputs.self->trig_cache;
                auto stepped = step_craft(inputs);
                if (!stepped) {
                    move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                        "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id) + ": "
                            + stepped.error().message);
                    continue;
                }
                unit.state.position = stepped.value().position;
                unit.state.rotation = stepped.value().rotation;
                craft_steps[index] = std::move(stepped).value();
                continue;
            }
            auto advanced = advance(unit, impl_->motion.find(unit.state.type_id), tick + 1);
            if (!advanced) {
                move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                    "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id)
                        + ": " + advanced.error().message);
            }
        }
        // Placement scratch is owned by this movement partition, after all movement branches.
        auto start = range.begin < moving.size() ? std::lower_bound(starts.begin(), starts.end(),
            moving[range.begin].state.entity_id,
            [](const auto& item, const EntityId id) { return item.first < id; }) : starts.end();
        for (auto index = range.begin; index < range.end; ++index) {
            if (move_errors[index]) continue;
            auto& unit = moving[index];
            while (start != starts.end() && start->first < unit.state.entity_id) ++start;
            if (!unit.position_history && start != starts.end() && start->first == unit.state.entity_id
                && start->second != unit.state.position && impl_->combat.find_target_type(unit.state.type_id) != nullptr) {
                unit.position_history = PositionHistory{start->second, start->second};
            }
            const auto transform = level_transform(unit);
            movement_builds[partition] += unit.matrix_builds;
            unit.matrix_builds = 0;
            if (!transform) move_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                "tick " + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id) + ": "
                    + transform.error().message);
        }
    });
    if (!moved) {
        return core::Result<void>::failure(moved.error());
    }
    for (auto& error : move_errors) {
        if (error) {
            return core::Result<void>::failure(std::move(*error));
        }
    }
    // Team releases are rare ordered commits; their members continue to use the normal parallel movement phase.
    auto& minds = craft_prep_.value().minds.value();
    for (const auto& partition : released_teams) for (const auto& [id, position] : partition) {
        const auto found = minds.find(id);
        if (found != minds.end()) apply_squadron_order(minds.at(id), MovePayload{position}, position, impl_->motion.squadrons);
    }
    for (const auto builds : movement_builds) tick_work.level_matrix_builds += builds;
    for (const auto& work : avoidance_work) {
        tick_work.avoidance_queries += work.queries;
        tick_work.avoidance_triangles += work.triangles;
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::open_staging() {
    staging_.emplace();
    staging_.value().crafts.emplace(impl_->crafts);
    // #530 PU-35, PU-39: the arrivals advance one frame; frame 150 ends an arrival. Serial over
    // the few arriving units.
    auto& arrivals = staging_.value().arrivals.emplace(impl_->arrivals);
    auto& unloaded = staging_.value().unloaded.emplace();
    const bool held = impl_->arrivals_held(); // OA-05
    for (auto iterator = arrivals.begin(); iterator != arrivals.end();) {
        if (held && !iterator->second.scripted) {
            ++iterator;
        } else if (advance_arrival(iterator->second); iterator->second.frame >= arrival_frames) {
            unloaded.push_back(iterator->first); // WR-40: ordered completion notification
            iterator = arrivals.erase(iterator);
        } else {
            ++iterator;
        }
    }
    staging_->departures = impl_->departures;
    staging_->sensor_jams = impl_->sensor_jams;
    for (auto& [id, departure] : staging_->departures) if (departure.frames_left > 0) --departure.frames_left;
    staging_.value().ledgers.emplace(impl_->ledgers);
    impl_->pad_stage.begin(impl_->pads, impl_->pads.size());
    impl_->construction_stage.begin(impl_->construction, impl_->construction.size() + impl_->pads.size());
    staging_.value().respawns.emplace(impl_->respawns);
    staging_.value().pad_requests.emplace();
    staging_.value().shares.emplace(impl_->shares);
    staging_.value().arrived_squadrons.emplace();
    staging_.value().earners.emplace(impl_->earners);
    staging_.value().next_id.emplace(impl_->next_id);
    staging_.value().pending_creations.emplace(impl_->pending_creations);
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::commit_moves() {
    const auto& moving = gather_.value().moving.value();
    const auto& unit_frames = craft_prep_.value().unit_frames;
    const auto& unit_containers = craft_prep_.value().unit_containers;
    const auto& craft_steps = movement_.value().craft_steps.value();
    auto& crafts = staging_.value().crafts.value();
    // DG-26: the defense each craft's locomotor set this frame, read by this frame's hits.
    moved_.emplace();
    auto& craft_defense = moved_.value().craft_defense.emplace();
    // WU-25 (presentation, not hashed): the squadrons whose leader closes on its target (FA-01).
    auto& closing_squadrons = moved_.value().closing_squadrons.emplace();
    mark("commit_moves", true);
    auto craft_cursor = crafts.mutable_begin();
    for (std::size_t index = 0; index < moving.size(); ++index) {
        if (craft_steps[index]) {
            crafts.assign_ordered(craft_cursor, moving[index].state.entity_id, craft_steps[index]->state);
            if (craft_steps[index]->closing) {
                const auto* frame = index < unit_frames.size() ? unit_frames[index] : nullptr;
                if (frame != nullptr && frame->leader == moving[index].state.entity_id) {
                    closing_squadrons.insert(unit_containers[index]);
                }
            }
            if (craft_steps[index]->defense.raw() != 0) {
                craft_defense.emplace(moving[index].state.entity_id, craft_steps[index]->defense);
            }
        }
    }

    mark("commit_moves", false);
    return core::Result<void>::success();
}

math::Vec3 session_detail::Tick::roster_offset(const SquadronFrame& frame, const EntityId craft) {
        const auto roster = frame.live_roster;
        const auto slot = static_cast<std::size_t>(std::find(roster.begin(), roster.end(), craft) - roster.begin());
        return frame.profile != nullptr && slot < frame.profile->offsets.size() ? frame.profile->offsets[slot]
                                                                                : math::Vec3{};
}

LiveUnit* session_detail::Tick::live_unit(std::vector<LiveUnit>& units, const EntityId id) {
    return detail::find_entity(units, id, [](const LiveUnit& row) { return row.state.entity_id; });
}

const CraftView* session_detail::Tick::craft_view(const EntityId id) {
    const auto& craft_views = craft_prep_.value().craft_views.value();

    return detail::find_entity(craft_views, id, [](const CraftView& row) { return row.id; });
}

void session_detail::Tick::claim_idle(const EntityId container, SquadronState& state, const math::Vec3& desired) {
    auto& minds = craft_prep_.value().minds.value();

        if (state.idle_cell) return;
        std::vector<CombatCell> taken;
        for (const auto& [other, mind] : minds) {
            if (other != container && mind.idle_cell) taken.push_back(*mind.idle_cell);
        }
        auto& hold = state.formation && state.formation->wait ? state.formation->wait->point : state.anchor;
        hold = desired;
        if (const auto cell = idle_cell_claim(desired, taken, impl_->map_box)) {
            state.idle_cell = cell;
            hold = idle_cell_point(*cell, desired.z, impl_->map_box);
        }
}

void session_detail::Tick::divert_target(const EntityId container, const EntityId target, const bool direct) {
    auto& moving = gather_.value().moving.value();
    auto& minds = craft_prep_.value().minds.value();
    if (const auto found = minds.find(container); found != minds.end() && found->second.formation) {
        auto& formation = minds.at(container).formation.value();
        if (target != invalid_entity_id) stop_waiting(minds.at(container));
        if (target != invalid_entity_id && target != formation.attack_target && !direct) {
            // WMV-18: splitting one team copies completion history and resets a completed
            // position base to its current position before adding the autonomous override.
            if (formation.complete && formation.base_target == invalid_entity_id) {
                if (const auto* team = live_unit(moving, container)) formation.base_position = team->state.position;
            }
            formation.attack_override = true;
            formation.complete = false;
            start_own_formation(minds.at(container));
        } else if (target == invalid_entity_id && formation.attack_override) {
            formation.attack_override = false;
            formation.complete = formation.has_reached_done;
        }
        // FS-42/FSC-73: accepted destination precedes the later path search.
        // Search refusal/failure therefore cannot undo targeting-tail retention.
        if (formation.attack_target != target) formation.attack_hardpoint = attack_hull;
        formation.attack_target = target;
    }
}

void session_detail::Tick::hand_target(const EntityId container, const EntityId previous, const EntityId target,
    const std::uint32_t hardpoint, const bool direct, const bool divert) {
    if (divert) divert_target(container, target, direct);
    auto& moving = gather_.value().moving.value();

        for (const auto& squadron : impl_->squadrons) {
            if (squadron.container != container) continue;
            for (const auto member : squadron.members) {
                auto* craft = live_unit(moving, member);
                if (craft == nullptr || !craft->combat) continue;
                if (target != invalid_entity_id) {
                    craft->combat->attack_target = target;
                    craft->combat->attack_hardpoint = hardpoint;
                    // WSQ-47: only a player attack carries the direct/pursuit flags.
                    craft->combat->direct = direct;
                } else if (craft->combat->attack_target == previous) {
                    craft->combat->attack_target = invalid_entity_id;
                    craft->combat->attack_hardpoint = no_hardpoint;
                    craft->combat->direct = false;
                }
            }
        }
}

void session_detail::Tick::let_go(const EntityId container, SquadronState& state) {
        if (state.target == invalid_entity_id) return;
        hand_target(container, state.target, invalid_entity_id, no_hardpoint, false, false);
        state.target = invalid_entity_id;
        state.target_hardpoint = attack_hull;
}

bool session_detail::Tick::still_waits(const SquadronState& state) const {
        return state.formation && state.formation->wait && (state.approach || tick + 1 <= state.formation->wait->until);
}

std::vector<SquadronFlight> session_detail::Tick::waiting_flights(const detail::MapStage<SquadronState>& minds) const {
        std::vector<SquadronFlight> waiting;
        for (const auto& squadron : impl_->squadrons) {
            const auto mind = minds.find(squadron.container);
            if (mind != minds.end() && still_waits(mind->second) && mind->second.formation->flight)
                waiting.push_back(*mind->second.formation->flight);
        }
        return waiting;
}

void session_detail::Tick::start_return_wait(SquadronState& state, const CraftView& leader) {
        std::uint64_t scanned = tick + 2;
        for (const auto member : state.roster) {
            const auto* craft = live_unit(std::as_const(gather_.value().moving.value()), member);
            if (craft != nullptr && craft->combat) scanned = std::max(scanned, craft->combat->next_scan_frame);
        }
        wait_to_return(state, {scanned + 1, circling_point(leader)});
}

math::Vec3 session_detail::Tick::circling_point(const CraftView& leader) {
        return {math::Fixed::from_raw(leader.position.x.raw() + leader.state.velocity.x.raw()),
            math::Fixed::from_raw(leader.position.y.raw() + leader.state.velocity.y.raw()), leader.profile->layer_z};
}

core::Result<void> session_detail::Tick::hold_before_return(const EntityId container, SquadronState& state,
    SquadronFrame& frame, const CraftView& leader) {
        auto& wait = *state.formation->wait;
        frame.moving = false;
        frame.lane.reset();
        frame.scans = true;
        if (state.approach) {
            const auto& table = impl_->motion.squadrons;
            const auto* centre = live_unit(std::as_const(gather_.value().moving.value()), container);
            auto flight = squadron_attack_flight(state.attack_path.value_or(SquadronAttackPath{}), frame.leader,
                centre != nullptr ? centre->state.position : leader.position,
                leader.profile->max_speed, table.side_error_min, table.side_error_max);
            if (!flight) return core::Result<void>::failure(flight.error());
            if (flight.value()) {
                frame.moving = true;
                frame.lane = flight.value();
            } else {
                state.approach = false;
                if (state.attack_path) state.attack_path->stack.clear();
                wait.point = circling_point(leader);
                let_go(container, state);
            }
        }
        if (!state.approach) claim_idle(container, state, wait.point);
        frame.hold = {wait.point.x, wait.point.y, leader.profile->layer_z};
        return core::Result<void>::success();
}

void session_detail::Tick::end_combat(const EntityId container, SquadronState& state, const CraftView* leader,
    const bool diverted) {
        state.cell.reset();
        state.joined = false;
        if (state.formation && state.formation->wait) return;
        // WMV-18: ending combat cannot replace an unfinished lost escort's
        // retained hold with its current position or claim that position as arrived.
        const bool pending_hold = state.escorted != invalid_entity_id
            && state.formation && !state.formation->complete
            && state.formation->base_target == invalid_entity_id && !state.idle_cell;
        if (diverted && leader != nullptr && !pending_hold) {
            start_return_wait(state, *leader);
            return;
        }
        if (state.mode == SquadronMode::idle && leader != nullptr && !pending_hold) {
            state.anchor = circling_point(*leader);
            if (state.target == invalid_entity_id) claim_idle(container, state, state.anchor);
        }
}

void session_detail::Tick::escort_context(detail::FormationAttackContext& formation, const LiveUnit* escorted) const {
        if (escorted == nullptr || !escorted->durability || !escorted->motion) return;
        const auto* health = impl_->health_profile(*escorted);
        if (health == nullptr || !health->damage_tracking) return;
        formation.escort = &*escorted->durability;
        formation.escort_moving = escorted->motion->kind != MotionKind::none;
}

const LiveUnit* session_detail::Tick::live_unit(const std::vector<LiveUnit>& units, const EntityId id) {
    return detail::find_entity(units, id, [](const LiveUnit& row) { return row.state.entity_id; });
}

} // namespace eawr::sim::tactical
