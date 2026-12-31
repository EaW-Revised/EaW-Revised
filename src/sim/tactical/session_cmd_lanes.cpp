#include "eawr/core/load_profile.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"
#include "eawr/sim/math/trig.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "blast_internal.hpp"
#include "fighters_internal.hpp"
#include "motion_internal.hpp"
#include "pathfind_internal.hpp"
#include "orders_internal.hpp"
#include "staging.hpp"
#include "session_cmd.hpp"
#include "session_land_internal.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"

#include "../../../third_party/entt/single_include/entt/entt.hpp"

#include <algorithm>
#include <array>
#include "diagnostic_timer.hpp"
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <deque>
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

// A plan submits the unit's new prediction: its layer rebuilds from this frame (AV-02,
// AV-15). `clip`: a waiting group member's plan frame, the end of its prediction (FM-10).
core::Result<void> session_detail::Tick::PlanLanes::submit(const EntityId unit_id, const LiveUnit& live, const std::size_t layer, const std::optional<std::uint64_t> clip) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& rebuilt = phase.tracked_.value().rebuilt.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    core::tick_profile::Scope submit_scope("serial.commands.submit");
    if (phase.impl_->motion.special_submit(live.state.type_id)) return core::Result<void>::success(); // AV-24
    rebuilt[layer] = true;
    if (!tracking) return core::Result<void>::success();
    tracking->views[layer].reset();
    tracking->samples.erase(unit_id);
    if (live.motion->kind != MotionKind::none) {
        const auto yaw = yaw_degrees(live.state.rotation);
        if (!yaw) return core::Result<void>::failure(yaw.error());
        auto fresh = sample_windows(*live.motion, frame, tracking->interval, tracking->windows,
            live.state.position, yaw.value(), clip);
        if (!fresh) return core::Result<void>::failure(fresh.error());
        TrackSamples samples;
        samples.current = fresh.value();
        samples.fresh = std::move(fresh).value();
        tracking->samples.emplace(unit_id, std::move(samples));
    }
    return core::Result<void>::success();
}

// PC-09: `live` waits for `search`, which has ended: its layer predicts the search's plan
// from the landing on (sample_ahead). The layer's windows keep their anchor: the landing,
// not the search's end, is the unit's submission (PC-08), so when the search ends (which
// depends on the slice size) changes only what a later search reads before the landing.
core::Result<void> session_detail::Tick::PlanLanes::publish(const EntityId unit_id, const LiveUnit& live, const Impl::SlicedSearch& search) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    const auto& table = phase.impl_->motion;
    core::tick_profile::Scope publish_scope("serial.commands.publish");
    if (!tracking) return core::Result<void>::success();
    const auto* footprint = held_footprint(table, live.state.type_id);
    const auto layer = footprint != nullptr ? dynamic_layer_index(footprint->layer) : std::nullopt;
    if (!layer) return core::Result<void>::success();
    tracking->views[*layer].reset();
    tracking->samples.erase(unit_id);
    const auto yaw = yaw_degrees(live.state.rotation);
    if (!yaw) return core::Result<void>::failure(yaw.error());
    const MotionState* current = live.motion && live.motion->kind != MotionKind::none ? &*live.motion : nullptr;
    const auto sample = [&](const std::uint64_t from) {
        return sample_ahead(current, search.frame, *search.plan, from, tracking->interval, tracking->windows,
            live.state.position, yaw.value());
    };
    const auto start = tracking->current_start[*layer];
    auto from_anchor = sample(start);
    if (!from_anchor) return core::Result<void>::failure(from_anchor.error());
    TrackSamples samples;
    samples.current = std::move(from_anchor).value();
    if (start != frame) {
        auto fresh = sample(frame);
        if (!fresh) return core::Result<void>::failure(fresh.error());
        samples.fresh = std::move(fresh).value();
    }
    tracking->samples.emplace(unit_id, std::move(samples));
    return core::Result<void>::success();
}

// The collision world a move in dynamic layer `layer` plans against (AV-01).
core::Result<void> session_detail::Tick::PlanLanes::world_for(const std::size_t layer, CollisionWorld& collisions, const EntityId mover) {
    auto& rebuilt = phase.tracked_.value().rebuilt.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    core::tick_profile::Scope collision_scope("serial.commands.collision-view");
    if (auto ensured = ensure_view(*tracking, table, staged, rebuilt, layer); !ensured) return ensured;
    if (auto statics = ensure_statics(*tracking, table, staged); !statics) return statics;
    const auto& rules = phase.impl_->movement_rules;
    if (mover != invalid_entity_id && (rules.no_group_dodging || rules.keep_formation)) {
        const auto& route = staged.at(mover).waypoints;
        if (route && route->fleet) {
            for (const auto& [id, other] : staged) {
                if (other.waypoints && other.waypoints->fleet == route->fleet
                    && (other.formation || (other.motion && other.motion->kind == MotionKind::path)))
                    collisions.fleet.push_back(id);
            }
            std::sort(collisions.fleet.begin(), collisions.fleet.end());
            collisions.ignore_fleet_in_transit = rules.no_group_dodging;
        }
    }
    collisions.interval = tracking->interval;
    collisions.layers[layer] = &*tracking->views[layer];
    collisions.statics = &*tracking->statics;
    collisions.map_bounds = phase.impl_->map_box.move_bounds; // MV-52
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::unit_failure(const EntityId unit_id, const core::Diagnostic& error) {

    return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
        "tick " + std::to_string(phase.tick) + " unit " + std::to_string(unit_id) + ": " + error.message));
}

core::Result<void> session_detail::Tick::PlanLanes::start_fleet(const std::vector<PlanJob>& jobs, CollisionWorld& mapping) {
    // One PC-08 search per ship, sharing the landing tick. Capture each layer before
    // the first submission invalidates the live view.
    std::sort(mapping.fleet.begin(), mapping.fleet.end());
    mapping.ignore_fleet_in_transit = phase.impl_->movement_rules.no_group_dodging;
    std::array<TrackingLayerView, 4> frozen;
    for (std::size_t layer = 0; layer < frozen.size(); ++layer) if (mapping.layers[layer]) {
        frozen[layer] = *mapping.layers[layer];
        mapping.layers[layer] = &frozen[layer];
    }
    for (const auto& job : jobs) if (auto result = start_sliced(job, &mapping); !result) return result;
    return core::Result<void>::success();
}

// PC-08: `job`'s search runs in slices from now on; its unit waits for the landing.
core::Result<void> session_detail::Tick::PlanLanes::start_sliced(const PlanJob& job, const CollisionWorld* snapshot) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    core::tick_profile::Scope sliced_scope("serial.commands.start-sliced");
    auto& live = staged.at(job.unit);
    CollisionWorld world;
    if (!snapshot) {
        if (auto built = world_for(job.layer, world, job.unit); !built) return built;
        snapshot = &world;
    }
    const auto landing = frame + table.avoidance->search_delay;
    const auto destination = clamp_move_destination(job.destination, phase.impl_->map_box); // MV-51
    auto sliced = phase.impl_->start_sliced(live, destination, job.max_speed, frame, landing, *snapshot);
    if (!sliced) return core::Result<void>::failure(sliced.error());
    // The wait's maximum speed is hashed only: a unit's own caps nothing it would not cap itself.
    auto max_speed = job.max_speed;
    if (!max_speed) max_speed = sliced.value().inputs.limits.max_speed;
    phase.impl_->searches.insert_or_assign(job.unit, std::move(sliced).value());
    live.formation = FormationWait{landing, destination, *max_speed, job.order, job.rank, true};
    return submit(job.unit, live, job.layer, landing);
}

// PC-08: the unit takes its sliced search's plan, while it still plans from what the search
// planned from; otherwise (a change the prediction could not see) it plans now.
core::Result<void> session_detail::Tick::PlanLanes::land(const PlanJob& job) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& staged = phase.tracked_.value().staged.value();
    core::tick_profile::Scope landing_scope("serial.commands.land");
    auto& live = staged.at(job.unit);
    auto found = phase.impl_->searches.find(job.unit);
    if (found == phase.impl_->searches.end()) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure, "no sliced search to land"));
    }
    const auto inputs = phase.impl_->path_inputs(live, found->second.max_speed);
    if (!inputs) return core::Result<void>::failure(inputs.error());
    if (inputs.value() == found->second.inputs && SpacePathService::ended(found->second.search)) {
        auto plan = SpacePathService::result(found->second.search);
        if (!plan) return core::Result<void>::failure(plan.error());
        // MV-51: the search planned to the clamped point, which the unit keeps as its target.
        const auto destination = clamp_move_destination(job.destination, phase.impl_->map_box);
        if (SpacePathService::exhausted(found->second.search)) {
            Impl::retain_path_failure(live, destination, frame, inputs.value().limits.max_speed);
        } else {
            if (auto taken = phase.impl_->take_plan(live, std::move(plan).value(), destination, frame); !taken)
                return taken;
        }
    } else {
        CollisionWorld world;
        if (auto built = world_for(job.layer, world, job.unit); !built) return built;
        if (auto planned = phase.impl_->plan_path(live, found->second.target, frame, &world, found->second.max_speed, nullptr);
            !planned) {
            return planned;
        }
    }
    if (live.formation && live.formation->failure_frame) {
        live.formation->order = job.order;
        live.formation->rank = job.rank;
    }
    phase.impl_->searches.erase(found);
    return submit(job.unit, live, job.layer, std::nullopt);
}

// The frozen searches deliberately ignore peers in transit. Resolve their actual
// destinations together, before pacing. No partial reservations survive a tick.
std::optional<std::pair<EntityId, core::Diagnostic>> session_detail::Tick::PlanLanes::park_fleets() {
    const auto& rules = phase.impl_->movement_rules;
    if (pending.empty() || !rules.parking_room || rules.sides >= motion_detail::whole(1)) return std::nullopt;
    auto& staged = phase.tracked_.value().staged.value();
    const auto frame = phase.tracked_.value().frame.value();
    const auto& table = phase.impl_->motion;
    using Key = std::pair<CommandKey, std::size_t>;
    struct Group {
        std::vector<const PlanJob*> jobs;
        std::vector<ParkingSlot> places;
    };
    std::map<Key, Group> groups;
    std::set<EntityId> arriving;
    for (const auto& job : pending) {
        const auto& unit = staged.at(job.unit);
        if (!unit.waypoints || !unit.waypoints->fleet || unit.formation
            || !unit.motion || unit.motion->nodes.empty()) continue;
        // A speed replan carries no pacing command, including after a slice.
        // Its live route still identifies the fleet whose places it must respect.
        groups[{*unit.waypoints->fleet, job.layer}].jobs.push_back(&job);
        arriving.insert(job.unit);
    }
    if (groups.empty()) return std::nullopt;
    motion_detail::Calc calc;
    const auto pose = [&](const LiveUnit& unit, math::Fixed yaw) {
        const auto& body = *table.footprint(unit.state.type_id);
        auto position = unit.state.position;
        if (unit.motion && !unit.motion->nodes.empty()) {
            const auto& last = unit.motion->nodes.back();
            position = last.position;
            yaw = unit.state.order.final_yaw.value_or(last.yaw);
        }
        const auto axis = motion_detail::heading(calc, yaw);
        return ParkingSlot{position, body.parking_room, body.parking_side, {axis.x, axis.y}};
    };
    // Failed searches stay where they are. Reserve them, and earlier arrivals
    // of staggered groups, before any moving proposal gets a place.
    for (const auto& [id, unit] : staged) {
        if (!unit.waypoints || !unit.waypoints->fleet || arriving.contains(id)) continue;
        const auto* body = table.footprint(unit.state.type_id);
        if (!body || !body->parking_room.raw()) continue;
        const auto layer = dynamic_layer_index(body->layer);
        if (!layer) continue;
        auto found = groups.find({*unit.waypoints->fleet, *layer});
        if (found == groups.end()) continue;
        const auto yaw = yaw_degrees(unit.state.rotation);
        if (!yaw) return std::pair{id, yaw.error()};
        found->second.places.push_back(pose(unit, yaw.value()));
    }
    const auto hit = [&](const ParkingSlot& a, const ParkingSlot& b) {
        return pathfind_detail::parking_hit(calc, {calc.sub(a.position.x, b.position.x),
            calc.sub(a.position.y, b.position.y)}, a.room, a.side, a.facing, b.room, b.side, b.facing);
    };
    for (auto& entry : groups) {
        auto& [jobs, places] = entry.second;
        std::sort(jobs.begin(), jobs.end(), [](const PlanJob* a, const PlanJob* b) {
            return std::tie(a->rank, a->unit) < std::tie(b->rank, b->unit);
        });
        for (const auto* job : jobs) {
            auto& unit = staged.at(job->unit);
            auto slot = pose(unit, {});
            if (std::any_of(places.begin(), places.end(), [&](const auto& other) { return hit(slot, other); })) {
                CollisionWorld world;
                if (auto built = world_for(job->layer, world, job->unit); !built) return std::pair{job->unit, built.error()};
                world.reserved = places;
                // Planning a repair must never cancel an already usable path
                // or install a retry wait if the original fallback also fails.
                auto proposal = unit;
                if (auto plan = phase.impl_->plan_path(proposal, job->destination, frame, &world, job->max_speed, nullptr); !plan)
                    return std::pair{job->unit, plan.error()};
                if (proposal.motion && proposal.motion->kind == MotionKind::path && !proposal.motion->nodes.empty()) {
                    unit.motion = std::move(proposal.motion);
                    slot = pose(unit, {});
                    if (auto result = submit(job->unit, unit, job->layer, std::nullopt); !result)
                        return std::pair{job->unit, result.error()};
                }
            }
            places.push_back(slot);
        }
        if (!calc.ok()) return std::pair{jobs.front()->unit, calc.error("fleet parking")};
    }
    return std::nullopt;
}

// The tick's path searches (AV-15, FM-07, FM-12; PC-05, PC-07, PC-08): queued in their
// planning order and planned when something else is about to read or change a layer (a
// group's slot mapping, a face, stop or other plan, a non-move command) and after the
// commands. A search reads only its own layer and the static layer (AV-01), so each dynamic
// layer is a lane: its jobs run in order, each submitting before the next, and the lanes run
// side by side, the next search of every lane together in the partitioned `plan-searches`
// phase. That is exactly the serial result. A job is one of three:
// - a sliced search landing this frame (`landing`): the unit takes its plan (PC-08);
// - a search, while its layer has spent fewer expansions this tick than the avoidance rules'
//   search_budget (PC-07): it may spend the rest of the budget, and a search that reaches it
//   is given up and starts again sliced;
// - once the budget is spent, a sliced search from the start: it lands search_delay frames
//   later, and the unit keeps its current plan until then (PC-04), predicted up to that frame.
// The first failed job in planning order answers.
std::optional<std::pair<EntityId, core::Diagnostic>> session_detail::Tick::PlanLanes::plan_pending() {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& staged = phase.tracked_.value().staged.value();
    core::tick_profile::Scope pending_scope("serial.commands.plan-pending");
    SpacePathService::Lanes<4>::Schedule schedule(pending, [](const PlanJob& job) { return job.layer; });
    while (true) {
        auto round = schedule.next();
        if (round.empty()) break;
        const std::size_t count = round.size();
        // Resolve approach slots in the same immutable lane as searches, including a
        // budget-empty job that will start sliced after this round (OR-28).
        std::vector<char> searches(count);
        std::vector<std::size_t> searching;
        for (std::size_t index = 0; index < count; ++index) {
            const auto& job = pending[round[index]];
            searches[index] = !job.landing && (job.approach || paths.remaining(job.layer) != 0) ? 1 : 0;
            if (searches[index] != 0) searching.push_back(index);
        }
        std::vector<CollisionWorld> worlds(count);
        std::vector<LiveUnit*> units(count);
        std::vector<PathSearchStats> work(count);
        std::vector<char> planned(count);
        std::vector<std::optional<core::Diagnostic>> errors(count);
        for (const auto index : searching) {
            const auto& job = pending[round[index]];
            units[index] = &staged.at(job.unit);
            if (auto built = world_for(job.layer, worlds[index], job.unit); !built) errors[index] = built.error();
        }
        const auto search = [&](const std::size_t index) {
            if (errors[index]) return;
            auto& job = pending[round[index]];
            core::tick_profile::JobScope path_job_scope("job.pending-search", job.unit, nullptr, units[index]->state.type_id);
            if (job.approach) {
                const auto& live = *units[index];
                const auto& ring = *job.approach;
                const auto& rules = *phase.impl_->motion.avoidance;
                const auto* footprint = tracked_footprint(phase.impl_->motion, live.state.type_id);
                const auto limits = phase.impl_->limits_of(live);
                if (!limits) { errors[index] = limits.error(); return; }
                auto slot = core::Result<std::optional<math::Vec3>>::success(std::nullopt);
                if (limits.value().max_speed.raw() > 0) {
                    const auto occupation = occupation_radius(
                        *footprint, limits.value().max_speed, limits.value().rate_of_turn, rules);
                    if (!occupation) { errors[index] = occupation.error(); return; }
                    slot = detail::open_approach_slot(job.destination, ring.centre, ring.target, live.state.position,
                        occupation.value(), rules, *footprint, worlds[index], job.unit, frame, live.state.order.through_hazards);
                }
                if (!slot) { errors[index] = slot.error(); return; }
                auto& sighting = units[index]->sighting;
                if (!slot.value()) {
                    // OR-28: no ring has room. The unit keeps the place it had, and plans to the target itself without one.
                    if (sighting) sighting->offset = ring.previous;
                    job.destination = ring.fallback;
                } else {
                    if (sighting) {
                        const auto moved = detail::place_offset(*slot.value(), job.destination);
                        if (!moved) { errors[index] = moved.error(); return; }
                        const auto offset = detail::offset_place(sighting->offset, moved.value());
                        if (!offset) { errors[index] = offset.error(); return; }
                        sighting->offset = offset.value();
                    }
                    job.destination = *slot.value();
                }
                job.approach.reset();
            }
            if (paths.remaining(job.layer) == 0) return;
            auto result = phase.impl_->plan_path_within(*units[index], job.destination, frame, &worlds[index], job.max_speed,
                &work[index], paths.remaining(job.layer));
            if (!result) {
                errors[index] = result.error();
                return;
            }
            planned[index] = result.value() ? 1 : 0;
        };
        if (searching.size() == 1) {
            core::tick_profile::Scope inline_scope("serial.commands.inline-search");
            search(searching.front());
        } else if (!searching.empty()) {
            core::tick_profile::prepare_jobs(searching.size());
            const auto searched = phase.executor.execute_phase("plan-searches", tick_partition_count, [&](const std::size_t partition) {
                const auto range = partition_range(partition, searching.size());
                for (auto index = range.begin; index < range.end; ++index) search(searching[index]);
            });
            if (!searched) return std::pair{pending[round[searching.front()]].unit, searched.error()};
        }
        for (std::size_t index = 0; index < count; ++index) {
            const auto& job = pending[round[index]];
            if (errors[index]) return std::pair{job.unit, std::move(*errors[index])};
            if (job.landing) {
                if (auto landed = land(job); !landed) return std::pair{job.unit, landed.error()};
                continue;
            }
            if (searches[index] != 0) {
                paths.charge(job.layer, work[index].expansions);
                if (planned[index] != 0) {
                    auto& live = *units[index];
                    if (live.formation && live.formation->failure_frame) {
                        live.formation->order = job.order;
                        live.formation->rank = job.rank;
                    }
                    if (auto submitted = submit(job.unit, *units[index], job.layer, std::nullopt); !submitted) {
                        return std::pair{job.unit, submitted.error()};
                    }
                    continue;
                }
            }
            if (auto sliced = start_sliced(job); !sliced) return std::pair{job.unit, sliced.error()};
        }
    }
    if (auto failed = park_fleets()) return failed;
    // A real path already includes acceleration, turns and the braking leg. Reduce
    // finish times in command order, retime disjoint paths together, then republish.
    std::map<CommandKey, math::Fixed> finishes;
    std::vector<std::pair<LiveUnit*, std::size_t>> paced;
    std::vector<MotionProfile> pacing_limits;
    std::map<CommandKey, std::vector<FleetPass>> passing;
    for (const auto& job : pending) {
        if (!job.landing) continue;
        auto& live = staged.at(job.unit);
        auto& route = live.waypoints;
        if (!route || route->fleet != job.order || !awaits_pacing(route->fleet_pacing)) continue;
        const auto pacing = std::exchange(route->fleet_pacing,
            route->fleet_pacing == FleetPacing::passing ? FleetPacing::flying : FleetPacing::none);
        if (!live.motion || live.motion->kind != MotionKind::path || live.motion->nodes.empty()) continue;
        auto& finish = finishes[job.order];
        finish = std::max(finish, live.motion->nodes.back().frame);
        const auto limits = phase.impl_->limits_of(live);
        if (!limits) return std::pair{job.unit, limits.error()};
        if (pacing == FleetPacing::passing) {
            const auto& table = phase.impl_->motion;
            const auto* body = table.footprint(live.state.type_id);
            auto profile = limits.value();
            const auto& movement = phase.impl_->movement_rules;
            if (movement.slow_only_while_turning) profile.turning_floor = movement.minimum_turning_speed;
            if (body) {
                const auto hull = passing_hull(table, *body);
                passing[job.order].push_back({job.unit, &*live.motion, profile, body->layer,
                    route->fleet_offset, hull.half, body->hull_sweep, hull.centre});
            }
        }
        pacing_limits.push_back(limits.value());
        paced.emplace_back(&live, job.layer);
    }
    if (!paced.empty()) {
        const auto& deadlines = std::as_const(finishes);
        const auto adjusted = phase.executor.execute_phase("fleet-pacing", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, paced.size());
            for (auto index = range.begin; index < range.end; ++index) {
                auto& live = *paced[index].first;
                pace_fleet_path(*live.motion, pacing_limits[index], deadlines.at(*live.waypoints->fleet));
            }
        });
        if (!adjusted) return std::pair{paced.front().first->state.entity_id, adjusted.error()};
        for (const auto& [live, layer] : paced) {
            const auto id = live->state.entity_id;
            if (auto result = submit(id, *live, layer, std::nullopt); !result) return std::pair{id, result.error()};
        }
        // A later group must see every earlier adjustment on this landing.
        // submit() invalidates the layer view, rebuilt by the next world_for().
        for (const auto& [key, ships] : passing) {
            if (!phase.passing_budget.remaining) break;
            if (ships.size() < 2 || ships.size() > FleetPassBudget::member_limit) continue;
            CollisionWorld world;
            for (const auto& ship : ships) {
                const auto layer = *dynamic_layer_index(ship.layer);
                if (!world.layers[layer]) {
                    if (auto result = world_for(layer, world); !result) return std::pair{ship.id, result.error()};
                }
            }
            // The tracking windows may end before a neighbouring fleet
            // reaches a bend. Split the gap between parallel centre lines
            // for the whole turn, including neighbours still waiting.
            const auto before = phase.passing_budget.remaining;
            const auto heading = staged.at(ships.front().id).waypoints->fleet_heading;
            motion_detail::Calc calc;
            const auto axis = motion_detail::heading(calc, heading);
            FleetCorridor corridor{{calc.neg(axis.y), axis.x}};
            const auto centre = [&](const math::Vec3& goal, math::Vec2 offset) {
                return calc.sub(calc.dot(goal.x, goal.y, corridor.normal.x, corridor.normal.y), offset.y);
            };
            const auto own = centre(ships.front().path->target, ships.front().offset);
            // How far this fleet's own layout reaches to each side: ship
            // offset, half hull and the clearance of the pass.
            math::Fixed above{}, below{};
            for (const auto& ship : ships) {
                const auto half = calc.add(calc.add(ship.hull.y, calc.abs(ship.centre.y)), motion_detail::whole(2));
                above = std::max(above, calc.add(ship.offset.y, half));
                below = std::max(below, calc.sub(half, ship.offset.y));
            }
            for (const auto& entry : staged) {
                const auto& other = entry.second;
                const auto& route = other.waypoints;
                // A neighbour still in its turn counts whenever it was ordered.
                if (!route || !route->fleet || route->fleet == key || (route->fleet->tick != key.tick
                        && route->fleet_pacing != FleetPacing::passing && route->fleet_pacing != FleetPacing::flying)
                    || route->fleet_heading != heading || (!other.formation && (!other.motion
                        || other.motion->kind != MotionKind::path))) continue;
                if (!phase.passing_budget.reserve(1)) break;
                const auto goal = other.formation ? other.formation->destination : other.motion->target;
                const auto across = centre(goal, route->fleet_offset);
                const auto line = calc.div(calc.add(own, across), motion_detail::whole(2));
                // A line the layout does not fit beside has no fleet on either side of it.
                if (calc.sub(line, own) > above && (!corridor.upper || line < *corridor.upper)) corridor.upper = line;
                if (calc.sub(own, line) > below && (!corridor.lower || line > *corridor.lower)) corridor.lower = line;
            }
            if (!calc.ok()) continue;
            auto* probe = pathfind_detail::installed_probe.load(std::memory_order_acquire);
            if (probe) probe->fleet_check_started();
            const auto result = fleet_pass(phase.executor, ships, world,
                phase.impl_->motion.avoidance->static_obstacle_bonus, &phase.passing_budget, corridor);
            if (probe) probe->fleet_checked(ships.front().id, world, before - phase.passing_budget.remaining,
                    phase.passing_budget.remaining);
            if (!result) return std::pair{ships.front().id, result.error()};
            if (!result.value()) continue;
            for (const auto& ship : ships) {
                if (auto published = submit(ship.id, staged.at(ship.id), *dynamic_layer_index(ship.layer), std::nullopt);
                    !published) return std::pair{ship.id, published.error()};
            }
        }
    }
    pending.clear();
    return std::nullopt;
}

// FO-07 to FO-10 (#552, #599): squadrons one command sends to the same point take their
// formation's slots around it, each at its own layer height, and its lanes. Serial, once per
// command. Without lanes (FM-28: ships move with them) each squadron only takes its slot.
core::Result<void> session_detail::Tick::PlanLanes::spread_squadrons(const std::vector<EntityId>& squadrons, const bool lanes) {
    auto& minds = phase.craft_prep_.value().minds.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& squadron_table = phase.impl_->motion.squadrons;
    core::tick_profile::Scope squadron_scope("serial.commands.squadron-slots");
    std::vector<GroupSquadron> members;
    members.reserve(squadrons.size());
    for (const auto id : squadrons) {
        const auto& state = minds.at(id);
        GroupSquadron member;
        member.position = staged.at(id).state.position;
        member.type = state.squadron_type;
        if (const auto* squadron = squadron_table.find_squadron(state.squadron_type);
            squadron != nullptr && !squadron->members.empty()) {
            if (const auto* craft = squadron_table.find_craft(squadron->members.front())) {
                // WMV-49: type maximum without a live object is unscaled.
                member.max_speed = squadron->formation_merge_max_speed.value_or(craft->max_speed);
                // WMV-48: merging reads the formation member's type without live modifiers.
                member.min_speed = squadron->formation_min_speed;
                member.attack_distance = craft->attack_distance;
            }
            // FO-08: the farthest slot plus the craft's soft radius.
            math::Fixed farthest{};
            for (const auto& offset : squadron->offsets) {
                auto reach = math::length(offset);
                if (!reach) return core::Result<void>::failure(reach.error());
                farthest = std::max(farthest, reach.value());
            }
            const auto* footprint = phase.impl_->motion.footprint(squadron->members.front());
            member.radius = math::Fixed::from_raw(farthest.raw() + (footprint != nullptr ? footprint->radius.raw() : 0));
        }
        members.push_back(member);
    }
    // Every squadron of the command flies to the same point; the slots keep its x and y.
    const auto destination = minds.at(squadrons.front()).anchor;
    auto slots = squadron_group_slots(members, destination);
    if (!slots) return core::Result<void>::failure(slots.error());
    for (std::size_t index = 0; index < squadrons.size(); ++index) {
        auto& state = minds.at(squadrons[index]);
        const auto& slot = slots.value()[index];
        state.anchor = {slot.point.x, slot.point.y, state.anchor.z};
        if (lanes && slot.lane) {
            // FO-10: the squadron flies its formation's path and its move ends at the line
            // through its slot square to that path (FO-02).
            state.lane = *slot.lane;
            state.lane->formation = squadrons[static_cast<std::size_t>(slot.lane->formation)];
            state.move_origin = {math::Fixed::from_raw(state.anchor.x.raw() - slot.lane->direction.x.raw()),
                math::Fixed::from_raw(state.anchor.y.raw() - slot.lane->direction.y.raw()), state.anchor.z};
        }
    }
    return core::Result<void>::success();
}

// FM-01 to FM-10: the tracked ships of one move command (in command order). One plans as a
// single move; two or more move as a group: each gets its slot and planning speed, the
// front ship of each layer plans now and the others wait, their predictions clipped.
core::Result<void> session_detail::Tick::PlanLanes::plan_group(const PlayerCommand& command, const std::vector<EntityId>& group) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    core::tick_profile::Scope group_scope("serial.commands.group");
    // MV-51: the group's slots spread around the clamped point; each slot is clamped again when it plans.
    const auto destination = clamp_move_destination(*point_move(command.payload), phase.impl_->map_box);
    const auto layer_of = [&](const LiveUnit& live) {
        return *dynamic_layer_index(tracked_footprint(table, live.state.type_id)->layer);
    };
    const auto& rules = phase.impl_->movement_rules;
    const auto* move = std::get_if<MovePayload>(&command.payload);
    const bool fleet_order = move && group.size() <= max_units_per_command
        && (rules.keep_formation || rules.no_group_dodging || rules.arrive_together);
    if (group.size() == 1 || !fleet_order) {
        for (const auto id : group) if (auto& route = staged.at(id).waypoints) route->fleet.reset();
    }
    if (group.size() == 1) {
        pending.push_back({group.front(), destination, std::nullopt, layer_of(staged.at(group.front())), command.key, 0,
            false, {}});
        return core::Result<void>::success();
    }
    // The slot mapping reads the layers: the queued searches plan first.
    if (auto failed = plan_pending()) return core::Result<void>::failure(std::move(failed->second));
    std::vector<FormationMember> members;
    members.reserve(group.size());
    CollisionWorld mapping;
    bool slowed = false; // DEV-66: engines lost, any other slowdown below the type's speed, or held still by an ability
    for (const auto unit_id : group) {
        auto& live = staged.at(unit_id);
        const auto* footprint = tracked_footprint(table, live.state.type_id);
        const auto limits = phase.impl_->limits_of(live);
        if (!limits) return core::Result<void>::failure(limits.error());
        const auto* normal = table.find(live.state.type_id);
        slowed = slowed || (normal && limits.value().max_speed < normal->max_speed);
        // An ability that holds the ship still leaves its speed limit unchanged.
        const auto* powers = live.abilities ? phase.impl_->abilities.find(live.state.type_id) : nullptr;
        slowed = slowed || (powers && ability_movement_disabled(*powers, *live.abilities));
        if (limits.value().max_speed.raw() <= 0) {
            if (live.waypoints) live.waypoints->fleet.reset();
            // FM-09a: no slot for a ship with no speed. Its order is accepted (MV-03) and
            // its old path cleared, so it stays as a stationary obstacle.
            if (auto planned = phase.impl_->plan_path(live, destination, frame, nullptr, math::Fixed{}, nullptr); !planned) {
                return planned;
            }
            if (auto submitted = submit(unit_id, live, layer_of(live), std::nullopt); !submitted) {
                return submitted;
            }
            continue;
        }
        const auto yaw = yaw_degrees(live.state.rotation);
        if (!yaw) return core::Result<void>::failure(yaw.error());
        const auto radius = occupation_radius(
            *footprint, limits.value().max_speed, limits.value().rate_of_turn, *table.avoidance);
        if (!radius) return core::Result<void>::failure(radius.error());
        members.push_back(FormationMember{unit_id, live.state.position, yaw.value(), footprint->layer,
            radius.value(), limits.value().max_speed, limits.value().rate_of_turn, footprint->radius,
            footprint->asteroid_damage, live.state.order.through_hazards, footprint->parking_room.raw() > 0,
            fleet_order && rules.keep_formation ? fleet_hull(table, *footprint) : math::Vec2{}});
        members.back().type_id = live.state.type_id;
        members.back().parking_side = footprint->parking_side;
        members.back().parking_yaw = live.state.order.final_yaw;
        if (auto built = world_for(layer_of(live), mapping); !built) return built;
    }
    // A fleet with a slowed ship keeps every place, as does a battle recorded without the
    // exchange: ships without a type exchange nothing.
    if (slowed || phase.impl_->setup.legacy_fleet_places) for (auto& m : members) m.type_id = {};
    if (fleet_order && members.size() >= 2) {
        const auto& prior = staged.at(members.front().entity).waypoints;
        // A synthesized waypoint command has today's tick and may collide with
        // another leg of the same sequence. Keep the original queued key.
        const auto fleet_key = prior && prior->active && !prior->points.empty()
            ? prior->points.front().key : command.key;
        std::optional<math::Fixed> heading;
        bool turning = false;
        if (prior && prior->fleet && rules.keep_formation) {
            std::size_t peers = 0;
            for (const auto& entry : staged)
                if (entry.second.waypoints && entry.second.waypoints->fleet == prior->fleet) ++peers;
            if (peers == members.size() && std::all_of(members.begin(), members.end(), [&](const auto& m) {
                const auto& route = staged.at(m.entity).waypoints;
                return route && route->fleet == prior->fleet;
            })) {
                heading = prior->fleet_heading;
                for (auto& m : members) m.offset = staged.at(m.entity).waypoints->fleet_offset;
                // DEV-66: the ships have not flown this layout yet while one of
                // them waits for its pass or is still under way on it.
                turning = std::any_of(members.begin(), members.end(), [&](const auto& m) {
                    const auto& live = staged.at(m.entity);
                    return live.waypoints->fleet_pacing == FleetPacing::passing
                        || (live.waypoints->fleet_pacing == FleetPacing::flying && live.motion
                            && live.motion->kind == MotionKind::path);
                });
            }
        }
        const bool current_turns = !phase.impl_->circle_layout && (!phase.impl_->setup.legacy_fleet_wheel
            || (phase.impl_->turn_transition && phase.tick >= *phase.impl_->turn_transition));
        bool mirrored = false;
        const auto next = rules.keep_formation
            ? fleet_layout(members, destination, heading, move->final_yaw, rules, &mirrored, current_turns)
            : std::nullopt;
        std::vector<FormationSlot> mapped;
        if (!next || !rules.arrive_together) {
            auto parking = map_group_move(members, destination, mapping, frame, *table.avoidance);
            if (!parking) return core::Result<void>::failure(parking.error());
            mapped = std::move(parking).value();
        }
        std::vector<PlanJob> jobs;
        for (auto& m : members) {
            auto& live = staged.at(m.entity);
            if (!live.waypoints) live.waypoints.emplace();
            auto& route = *live.waypoints;
            route.fleet = fleet_key;
            route.fleet_pacing = !rules.arrive_together ? FleetPacing::none
                : next && (mirrored || turning || (heading && next != heading && current_turns))
                    && rules.no_group_dodging ? FleetPacing::passing : FleetPacing::normal;
            route.fleet_heading = next.value_or(math::Fixed{});
            const auto slot = std::find_if(mapped.begin(), mapped.end(), [&](const auto& s) { return s.entity == m.entity; });
            const auto target = next ? fleet_destination(destination, m.offset, *next) : slot->destination;
            route.fleet_offset = next ? m.offset : math::Vec2{
                math::Fixed::from_raw(target.x.raw() - destination.x.raw()),
                math::Fixed::from_raw(target.y.raw() - destination.y.raw())};
            const auto cap = rules.arrive_together ? m.max_speed : slot->max_speed;
            const auto rank = static_cast<std::uint32_t>(rules.arrive_together ? jobs.size()
                : static_cast<std::size_t>(slot - mapped.begin()));
            if (!rules.arrive_together && slot->delay) {
                live.formation = FormationWait{frame + slot->delay, target, cap, fleet_key, rank, false};
            } else jobs.push_back({m.entity, target, cap, layer_of(live), fleet_key, rank, false, {}});
            if (rules.keep_formation || rules.no_group_dodging) mapping.fleet.push_back(m.entity);
        }
        if (rules.arrive_together) {
            if (jobs.size() <= FleetPassBudget::member_limit
                && staged.at(jobs.front().unit).waypoints->fleet_pacing == FleetPacing::passing) {
                // Admit a whole turn at once. The existing unsliced FM-10
                // wait carries the assignment, order and rank in checkpoints
                // and state hashes. The current motion continues until PC-08.
                if (turn_started) {
                    for (const auto& job : jobs) staged.at(job.unit).formation =
                        FormationWait{frame + 1, job.destination, *job.max_speed, job.order, job.rank, false};
                    return core::Result<void>::success();
                }
                turn_started = true;
            }
            return start_fleet(jobs, mapping);
        } else {
            for (const auto& m : members) {
                auto& live = staged.at(m.entity);
                if (live.formation) {
                    if (auto result = submit(m.entity, live, layer_of(live), live.formation->frame); !result) return result;
                }
            }
            pending.insert(pending.end(), jobs.begin(), jobs.end());
        }
        return core::Result<void>::success();
    }
    for (const auto& member : members) {
        auto& route = staged.at(member.entity).waypoints;
        if (route) route->fleet.reset();
    }
    const auto slots = [&] {
        core::tick_profile::Scope mapping_scope("serial.commands.group-mapping");
        return map_group_move(members, destination, mapping, frame, *table.avoidance);
    }();
    if (!slots) return core::Result<void>::failure(slots.error());
    for (std::size_t rank = 0; rank < slots.value().size(); ++rank) {
        const auto& slot = slots.value()[rank];
        if (slot.delay == 0) continue;
        auto& live = staged.at(slot.entity);
        live.formation = FormationWait{frame + slot.delay, slot.destination, slot.max_speed, command.key,
            static_cast<std::uint32_t>(rank), false};
        if (auto submitted = submit(slot.entity, live, layer_of(live), live.formation->frame); !submitted) {
            return submitted;
        }
    }
    for (std::size_t rank = 0; rank < slots.value().size(); ++rank) {
        const auto& slot = slots.value()[rank];
        if (slot.delay != 0) continue;
        pending.push_back({slot.entity, slot.destination, slot.max_speed, layer_of(staged.at(slot.entity)), command.key,
            static_cast<std::uint32_t>(rank), false, {}});
    }
    return core::Result<void>::success();
}

// OR-05, OR-06: a unit plans towards the approach slot the orders phase mapped, serially in
// ascending ID. A unit a hit destroyed this tick is gone.
// Plans `live` towards the slot from this frame and keeps the mapping's prediction frame. A
// tracked unit's search is a job of its lane (PC-07, PC-08), queued in the same order.
core::Result<void> session_detail::Tick::PlanLanes::plan_approach(const EntityId unit_id, LiveUnit& live, const Impl::ApproachPlan& plan) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    const auto& table = phase.impl_->motion;
    if (live.formation && live.formation->failure_frame) return core::Result<void>::success();
    live.formation.reset();
    const auto* footprint = table.avoidance ? tracked_footprint(table, live.state.type_id) : nullptr;
    std::optional<std::size_t> layer;
    if (footprint != nullptr) layer = dynamic_layer_index(footprint->layer);
    live.approach = Approach{plan.prediction_frame};
    const auto previous = live.sighting ? live.sighting->offset : math::Vec3{};
    if (live.sighting && plan.offset) live.sighting->offset = *plan.offset;
    if (tracking && layer) {
        std::optional<ApproachRing> ring;
        if (plan.centre) {
            const auto fallback = detail::offset_place(plan.base, previous);
            if (!fallback) return core::Result<void>::failure(fallback.error());
            ring = ApproachRing{*plan.centre, plan.target, fallback.value(), previous};
        }
        pending.push_back({unit_id, plan.slot, std::nullopt, layer.value_or(0), CommandKey{}, 0, false, ring});
        return core::Result<void>::success();
    }
    if (auto planned = phase.impl_->plan_path(live, plan.slot, frame, nullptr, std::nullopt, nullptr); !planned) return planned;
    if (layer && live.motion) return submit(unit_id, live, *layer, std::nullopt);
    return core::Result<void>::success();
}

// AB-24: a ship whose speed multiplier changed plans its move again from this frame, towards
// the same point, as a move order would (a group member still waiting keeps its wait).
core::Result<void> session_detail::Tick::PlanLanes::replan(const EntityId unit_id) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    const auto found = staged.find(unit_id);
    if (found == staged.end()) return core::Result<void>::success();
    auto& live = found->second;
    if (!live.motion || live.motion->kind != MotionKind::path || live.formation) return core::Result<void>::success();
    const auto target = live.motion->target;
    const auto* footprint = table.avoidance ? tracked_footprint(table, live.state.type_id) : nullptr;
    const auto layer = footprint != nullptr ? dynamic_layer_index(footprint->layer) : std::nullopt;
    const bool layered = layer.has_value();
    const auto layer_index = layer.value_or(0);
    // A tracked unit's search is a job of its lane (PC-07, PC-08).
    if (tracking && layered) {
        pending.push_back({unit_id, target, std::nullopt, layer_index, CommandKey{}, 0, false, {}});
        return core::Result<void>::success();
    }
    if (auto planned = phase.impl_->plan_path(live, target, frame, nullptr, std::nullopt, nullptr); !planned) return planned;
    if (layered) return submit(unit_id, live, layer_index, std::nullopt);
    return core::Result<void>::success();
}

// OR-29/WTA-28: the AI's attack positioning diverts a unit attacking or attack-moving on a unit to a point. Its order,
// target and lock stay, so it keeps locking that target on the way (OR-12); it plans a move to the point as `replan`
// does and drops its approach mapping until that movement ends (OR-06 then resumes the approach). A unit without such an
// order, a squadron container or craft (they fly by their team), a unit that cannot move and one whose locomotor a script
// suspended are left alone, as the original's diversion leaves a formation with a suspended member.
core::Result<void> session_detail::Tick::PlanLanes::attack_detour(const AttackDetourPayload& detour, const EntityId unit_id) {
    const auto& frame = phase.tracked_.value().frame.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    const auto found = staged.find(unit_id);
    if (found == staged.end()) return core::Result<void>::success();
    auto& live = found->second;
    const auto& order = live.state.order;
    if ((order.kind != OrderKind::attack && order.kind != OrderKind::attack_move) || order.target == invalid_entity_id
        || !live.motion || live.suspended_locomotor) return core::Result<void>::success();
    if (std::any_of(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(), [&](const auto& row) {
            return row.container == unit_id || std::find(row.members.begin(), row.members.end(), unit_id) != row.members.end();
        })) return core::Result<void>::success();
    if (live.formation && live.formation->failure_frame) return core::Result<void>::success();
    live.state.order.detour = detour.point;
    live.formation.reset();
    live.approach.reset();
    const auto* footprint = table.avoidance ? tracked_footprint(table, live.state.type_id) : nullptr;
    const auto layer = footprint != nullptr ? dynamic_layer_index(footprint->layer) : std::nullopt;
    const bool layered = layer.has_value();
    const auto layer_index = layer.value_or(0);
    // A tracked unit's search is a job of its lane (PC-07, PC-08).
    if (tracking && layered) {
        pending.push_back({unit_id, detour.point, std::nullopt, layer_index, CommandKey{}, 0, false, {}});
        return core::Result<void>::success();
    }
    if (auto planned = phase.impl_->plan_path(live, detour.point, frame, nullptr, std::nullopt, nullptr); !planned) return planned;
    if (layered && live.motion) return submit(unit_id, live, layer_index, std::nullopt);
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::queue_targeted_autofire() {
    auto& arrivals = phase.staging_.value().arrivals.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& minds = phase.craft_prep_.value().minds.value();
    const auto attack_target = [&](const LiveUnit& unit) {
        if (unit.combat) return unit.combat->attack_target;
        const auto team = minds.find(unit.state.entity_id);
        return team == minds.end() ? invalid_entity_id : team->second.target;
    };
    if (std::none_of(phase.impl_->abilities.profiles.begin(), phase.impl_->abilities.profiles.end(), [](const auto& profile) {
            return std::any_of(profile.special.begin(), profile.special.end(), [](const auto& nested) {
                return nested.style == SpecialActivationStyle::user_input && attack_target_ability(nested.kind).has_value();
            });
        })) return core::Result<void>::success();
    std::vector<const LiveUnit*> holders;
    for (const auto& [id, unit] : staged) {
        if (unit.abilities && (unit.combat || phase.impl_->lucky_slot(unit)) && attack_target(unit) != invalid_entity_id
            && !arrivals.contains(id)) holders.push_back(&unit);
    }
    if (holders.empty()) return core::Result<void>::success();
    std::vector<std::vector<PlayerCommand>> candidates(holders.size());
    const auto prepared = phase.executor.execute_phase("targeted-autofire", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, holders.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& unit = *holders[i];
            const auto id = unit.state.entity_id;
            const bool departed = std::any_of(phase.impl_->quits.begin(), phase.impl_->quits.end(),
                [&](const PlayerQuit& quit) { return quit.player == unit.state.owner; });
            const bool takeover = phase.impl_->setup.departure_policy
                && std::binary_search(phase.impl_->basic_ai.begin(), phase.impl_->basic_ai.end(), unit.state.owner);
            if (departed && !takeover) continue;
            const auto* profile = phase.impl_->abilities.find(unit.state.type_id);
            const auto target = staged.find(attack_target(unit));
            if (profile == nullptr || target == staged.end() || target->first == id) continue;
            const bool human = phase.impl_->abilities.human(unit.state.owner);
            for (const auto& candidate : profile->special) {
                const auto served = candidate.style == SpecialActivationStyle::user_input
                    ? attack_target_ability(candidate.kind) : std::nullopt;
                if (!served) continue;
                if (!unit.combat && *served != AbilityKind::lucky_shot) continue;
                const auto slot = ability_slot(*profile, *served);
                if (!slot) continue;
                const auto& state = unit.abilities->slots[*slot];
                if (state.active || (human && !state.autofire)) continue;
                if (*served == AbilityKind::lucky_shot) {
                    if ((state.lucky_autofire_set && !state.autofire)
                        || phase.impl_->lucky_profile(unit) != &candidate
                        || !ability_ready(profile->abilities[*slot], state, phase.impl_->ability_gate(unit, phase.tick), phase.tick)
                        || !phase.impl_->lucky_target_valid(unit, target->second)
                        || !phase.impl_->lucky_in_range(unit, target->second)) continue;
                } else if (*served != AbilityKind::concentrate_fire) {
                    const auto* beam = phase.impl_->beam_profile(unit, *served);
                    if (beam != &candidate || !phase.impl_->beam_usable(unit, *served, phase.tick)
                        || !phase.impl_->beam_target_valid(unit, target->second, *beam)
                        || !phase.impl_->beam_in_range(unit, target->second, *beam)) continue;
                } else {
                    if (phase.impl_->concentrate_profile(unit) != &candidate) continue;
                    const auto& special = unit.abilities->special.slots[static_cast<std::size_t>(&candidate - profile->special.data())];
                    const auto* target_profile = phase.impl_->combat.find(target->second.state.type_id);
                    if (special.cancelled || unit.abilities->special.service_cancelled || candidate.initially_enabled == false
                        || !ability_ready(profile->abilities[*slot], state, phase.impl_->ability_gate(unit, phase.tick), phase.tick)
                        || !phase.impl_->is_hostile_to(unit.state.owner, target->second.state.owner)
                        || target_profile == nullptr
                        || !special_type_matches(candidate.filter, target->second.state.type_id, target_profile->category_bits)) continue;
                }
                // CF and beam candidates of one holder share this key; successful
                // switch-on consumes the pass by unit ID, never by command key (WAB-36).
                candidates[i].push_back(PlayerCommand{synthesised_command_key(phase.tick, unit.state.owner, id), {id},
                    AbilityPayload{*served, AbilityAction::activate, target->first}});
            }
        }
    });
    if (!prepared) return prepared;
    for (auto& holder : candidates) for (auto& candidate : holder)
        autofire_commands.push_back(std::move(candidate));
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::prepare_paths() {
    const auto& combat_turns = phase.targets_.value().combat_turns.value();
    const auto& approaches = phase.orders_.value().approaches.value();
    auto& replans = phase.tracked_.value().replans.value();
    const auto& frame = phase.tracked_.value().frame.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    // A-04: a unit that turns toward its ordered target plans a turn in place as a face order of
    // this tick would, before this tick's commands (which may replace it). A unit a hit
    // destroyed this tick is gone.
    for (const auto& [unit_id, point] : combat_turns) {
        const auto found = staged.find(unit_id);
        if (found == staged.end()) continue;
        auto& live = found->second;
        if (auto planned = phase.impl_->plan_order(live, FacePayload{point}, frame); !planned) {
            return unit_failure(unit_id, planned.error());
        }
        const auto* footprint = table.avoidance ? tracked_footprint(table, live.state.type_id) : nullptr;
        const auto layer = footprint != nullptr ? dynamic_layer_index(footprint->layer) : std::nullopt;
        if (layer && live.motion) {
            if (auto submitted = submit(unit_id, live, *layer, std::nullopt); !submitted) {
                return unit_failure(unit_id, submitted.error());
            }
        }
    }

    for (const auto& [unit_id, plan] : approaches) {
        const auto found = staged.find(unit_id);
        if (found == staged.end()) continue;
        if (auto planned = plan_approach(unit_id, found->second, plan); !planned) {
            return unit_failure(unit_id, planned.error());
        }
    }

    // PC-08: every sliced search runs one slice, side by side in the `plan-searches` phase; a
    // search that lands this frame runs to its end.
    if (!phase.impl_->searches.empty()) {
        std::vector<std::pair<const EntityId, Impl::SlicedSearch>*> running;
        for (auto& entry : phase.impl_->searches) running.push_back(&entry);
        std::vector<TypeId> profile_types;
        if (core::tick_profile::active_jobs) {
            profile_types.reserve(running.size());
            for (const auto* entry : running) {
                const auto unit = staged.find(entry->first);
                profile_types.push_back(unit == staged.end() ? TypeId{} : unit->second.state.type_id);
            }
        }
        const auto slice = table.avoidance->search_slice;
        core::tick_profile::prepare_jobs(running.size());
        const auto sliced = phase.executor.execute_phase("plan-searches", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, running.size());
            for (auto index = range.begin; index < range.end; ++index) {
                auto& search = running[index]->second;
                core::tick_profile::JobWork job_work;
                const auto limit = SpacePathService::slice_limit(frame, search.frame, slice);
                if (core::tick_profile::active_jobs) {
                    job_work.before = SpacePathService::expansions(search.search); job_work.deadline = search.frame; job_work.limit = limit;
                }
                core::tick_profile::JobScope sliced_job_scope(search.frame <= frame ? "job.sliced-landing" : "job.sliced-slice",
                    running[index]->first, &job_work, profile_types.empty() ? TypeId{} : profile_types[index]);
                PathSearchStats job_stats;
                static_cast<void>(SpacePathService::step(search.search, limit, core::tick_profile::active_jobs ? &job_stats : nullptr));
                if (core::tick_profile::active_jobs) {
                    job_work.after = SpacePathService::expansions(search.search); job_work.children = job_stats.children;
                    job_work.queries = job_stats.queries; job_work.leaves = job_stats.leaves; job_work.narrow = job_stats.narrow;
                }
            }
        });
        if (!sliced) return core::Result<void>::failure(sliced.error());
        // PC-09 (#613): a search that has ended publishes its plan to its unit's layer at once,
        // as FoC's plan would be there from the frame it was made (PC-02); its unit still takes
        // it at the landing. In ascending unit ID.
        for (auto& [unit_id, search] : phase.impl_->searches) {
            if (search.plan || !SpacePathService::ended(search.search)) continue;
            const auto found = staged.find(unit_id);
            if (found == staged.end() || !found->second.formation || !found->second.formation->sliced) continue;
            // The fleet publishes its paced plans at the common landing. Publishing
            // an unpaced member early would make neighbours depend on slice size.
            const auto& route = found->second.waypoints;
            if (route && route->fleet && awaits_pacing(route->fleet_pacing)) continue;
            auto plan = SpacePathService::result(search.search);
            if (!plan) continue; // the landing reports it
            search.plan = std::move(plan).value();
            if (auto published = publish(unit_id, found->second, search); !published) {
                return unit_failure(unit_id, published.error());
            }
        }
    }

    // FM-08, FM-10, PC-08: waiting ships whose plan is due (staggered group members, and sliced
    // searches that land) plan first, in the order of their commands and then each group's
    // planning order.
    if (tracking) {
        std::vector<std::tuple<CommandKey, std::uint32_t, EntityId>> due;
        for (const auto& [id, live] : staged) {
            if (live.formation && live.formation->frame <= frame) due.emplace_back(live.formation->order, live.formation->rank, id);
        }
        std::sort(due.begin(), due.end());
        std::vector<PlanJob> turn;
        CollisionWorld mapping;
        for (const auto& entry : due) {
            auto& live = staged.at(std::get<2>(entry));
            const auto wait = *live.formation;
            if (!wait.sliced && !wait.failure_frame && live.waypoints && live.waypoints->fleet == wait.order
                && live.waypoints->fleet_pacing == FleetPacing::passing) {
                if (turn_started && (turn.empty() || turn.front().order != wait.order)) {
                    live.formation->frame = frame + 1;
                    continue;
                }
                turn_started = true;
                const auto id = std::get<2>(entry);
                const auto layer = *dynamic_layer_index(tracked_footprint(table, live.state.type_id)->layer);
                if (!mapping.layers[layer]) {
                    if (auto result = world_for(layer, mapping); !result) return unit_failure(id, result.error());
                }
                mapping.fleet.push_back(id);
                turn.push_back({id, wait.destination, wait.max_speed, layer, wait.order, wait.rank, false, {}});
                continue;
            }
            live.formation.reset();
            const auto sliced = wait.sliced ? phase.impl_->searches.find(std::get<2>(entry)) : phase.impl_->searches.end();
            const bool landing = sliced != phase.impl_->searches.end() && sliced->second.frame == frame;
            pending.push_back({std::get<2>(entry), wait.destination, wait.max_speed,
                *dynamic_layer_index(tracked_footprint(table, live.state.type_id)->layer), wait.order, wait.rank, landing, {}});
        }
        if (!turn.empty()) {
            if (auto result = start_fleet(turn, mapping); !result) return unit_failure(turn.front().unit, result.error());
        }
    }

    // The replans read the layers and the due waits' new plans: the queued searches plan first.
    if (!replans.empty() && !pending.empty()) {
        if (auto failed = plan_pending()) return unit_failure(failed->first, failed->second);
    }
    for (const auto unit_id : replans) {
        if (auto planned = replan(unit_id); !planned) return unit_failure(unit_id, planned.error());
    }

    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::prepare_commands() {
    auto& reinforcement_work = phase.gather_.value().reinforcement_work.value();
    auto& ledgers = phase.staging_.value().ledgers.value();
    auto& shares = phase.staging_.value().shares.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    const auto& table = phase.impl_->motion;
    // Commands phase: serial, in canonical (tick, player, sequence) order.
    phase.commands_.emplace();
    phase.beacons_ = phase.impl_->beacons;
    // HCB-12d: deadline seam at the agreed command tick, independent of worker count.
    std::erase_if(phase.beacons_, [this](const BeaconState& beacon) { return beacon.expires_tick <= phase.tick; });
    // SAE-10: workers test a whole ring against shared immutable staged collision views.
    // The ordinary command below still rechecks after earlier ordered commands.
    auto& searches = phase.commands_->searches;
    for (const auto& [key, request] : phase.impl_->reinforcement_searches) {
        if (key.tick != phase.tick) continue;
        searches.push_back(Commands::Search{key, request, {}, {}, {}});
    }
    std::array<CollisionWorld, 4> search_worlds;
    std::vector<UnitState> prevention_units;
    if (!searches.empty()) {
        for (const auto& part : phase.gather_->prevention_ids) {
            for (const auto id : part) {
                const auto found = staged.find(id);
                if (found != staged.end()) prevention_units.push_back(found->second.state);
            }
        }
        std::array<bool, 4> prepared{};
        for (const auto& search : searches) {
            const auto& payload = std::get<ReinforcePayload>(phase.impl_->pending.at(search.key).payload);
            const auto* footprint = table.footprint(payload.type);
            auto layer = footprint != nullptr ? footprint->layer : SpaceLayer::none;
            if (layer == SpaceLayer::none && table.squadrons.find_squadron(payload.type)) layer = SpaceLayer::corvette;
            const auto selected = dynamic_layer_index(layer);
            if (tracking && selected && !prepared[*selected]) {
                if (auto built = world_for(*selected, search_worlds[*selected]); !built) return built;
                prepared[*selected] = true;
            }
        }
        if (tracking) {
            auto& layers = phase.commands_->searched_layers.emplace(0U);
            for (std::size_t layer = 0; layer < prepared.size(); ++layer) if (prepared[layer]) layers |= 1U << layer;
        }
        const auto searched = phase.executor.execute_phase("reinforcement-search", tick_partition_count,
            [&](const std::size_t partition) {
                const auto range = partition_range(partition, searches.size());
                for (auto index = range.begin; index < range.end; ++index) {
                    auto& search = searches[index];
                    const auto& payload = std::get<ReinforcePayload>(phase.impl_->pending.at(search.key).payload);
                    const auto player = search.key.player_id;
                    const auto* account = phase.impl_->economy.player(player);
                    search.result.next_attempt = search.request.attempt;
                    search.result.position = payload.position;
                    // SAE-03/10: wait for pool/population admission before spending a ring.
                    // These are sparse ledger/share reads; the ordered command rechecks them.
                    const auto ledger = std::find_if(ledgers.begin(), ledgers.end(),
                        [player](const PlayerEconomy& entry) { return entry.player == player; });
                    if (account == nullptr || ledger == ledgers.end() || phase.impl_->outcome
                        || phase.impl_->economy.disabled_types.contains(payload.type)
                        || std::find(ledger->pool.begin(), ledger->pool.end(), payload.type) == ledger->pool.end()) continue;
                    std::int64_t owned = 0;
                    for (const auto& [id, share] : shares) {
                        static_cast<void>(id);
                        if (share.owner == player) owned += share.share;
                    }
                    const auto population = population_count(owned, phase.impl_->economy.population_allow_fraction);
                    if (population > account->population_cap
                        || phase.impl_->population_of(payload.type) > account->population_cap - population) continue;
                    const auto* footprint = table.footprint(payload.type);
                    auto layer = footprint != nullptr ? footprint->layer : SpaceLayer::none;
                    if (layer == SpaceLayer::none && table.squadrons.find_squadron(payload.type)) layer = SpaceLayer::corvette;
                    const auto selected = dynamic_layer_index(layer);
                    const auto* collisions = selected && prepared[*selected] ? &search_worlds[*selected] : nullptr;
                    auto attempt = search.request.attempt;
                    const DiagnosticTimer search_timer;
                    if (attempt == 0) {
                        // SAE-10: prevention alone selects the starting radius, even in fog.
                        for (const auto& unit : prevention_units) {
                            if (phase.impl_->allied(unit.owner, player)) continue;
                            const auto* prevention = phase.impl_->economy.prevention_of(unit.type_id);
                            const auto dx = math::detail::unsigned_magnitude(unit.position.x.raw() - payload.position.x.raw());
                            const auto dy = math::detail::unsigned_magnitude(unit.position.y.raw() - payload.position.y.raw());
                            auto distance = math::detail::multiply_u64(dx, dx);
                            static_cast<void>(math::detail::add_magnitude(distance, math::detail::multiply_u64(dy, dy)));
                            const auto radius = static_cast<std::uint64_t>(prevention->radius.raw());
                            if (math::detail::compare(distance, math::detail::multiply_u64(radius, radius)) < 0) {
                                attempt = 11; // first angle at radius 1000
                                break;
                            }
                        }
                    }
                    const auto count = attempt == 0 ? 1U : 10U;
                    search.result.next_attempt = attempt == 0 ? 1U : attempt + 10;
                    search.result.position = payload.position;
                    for (std::uint32_t angle = 0; angle < count; ++angle) {
                        const auto candidate = reinforcement_search_candidate(payload.position, attempt + angle,
                            payload.facing_yaw.value_or(account != nullptr ? account->reinforcement_yaw : math::Fixed{}), phase.impl_->economy.bounds);
                        if (!candidate) break;
                        ++search.result.candidates;
                        search.result.position = *candidate;
                        const auto valid = phase.impl_->placement_valid(player, payload.type, *candidate, staged, phase.tick + 1,
                            collisions, &search.work, &prevention_units, payload.facing_yaw);
                        if (!valid) { search.error = valid.error(); break; }
                        if (valid.value()) {
                            search.result.valid = true;
                            search.result.next_attempt = attempt;
                            break;
                        }
                    }
                    search.work.nanoseconds = search_timer.elapsed_nanoseconds();
                    search.result.predictions = search.work.predictions;
                    search.result.nanoseconds = search.work.nanoseconds;
                }
            });
        if (!searched) return searched;
        for (const auto& search : searches) {
            if (search.error) return core::Result<void>::failure(*search.error);
            reinforcement_work.predictions += search.work.predictions;
            reinforcement_work.collision_queries += search.work.collision_queries;
            reinforcement_work.nanoseconds += search.work.nanoseconds;
            for (std::size_t gate = 0; gate < search.work.rejections.size(); ++gate) {
                reinforcement_work.rejections[gate] += search.work.rejections[gate];
            }
        }
    }
    // SAE-10: a replay does not search, but this tick's commands read the views as they stood when the recorded tick searched.
    if (const auto* searched = phase.impl_->searched_tick(phase.tick); searches.empty() && searched != nullptr && tracking) {
        for (std::size_t layer = 0; layer < search_worlds.size(); ++layer) {
            if (((searched->layers >> layer) & 1U) == 0) continue;
            if (auto built = world_for(layer, search_worlds[layer]); !built) return built;
        }
    }
    phase.commands_.value().diagnostics.emplace();
    // HCB-59: ready routes re-enter the existing group planner in stable order.
    // These are retained simulation transitions, not new player commands or replay events.
    if (!phase.orders_->waypoint_ready.empty()) {
        waypoint_legs.emplace();
        std::map<std::pair<CommandKey, CommandKey>, PlayerCommand> next_legs;
        for (const auto id : phase.orders_->waypoint_ready) {
            const auto found = staged.find(id);
            if (found == staged.end() || !found->second.waypoints) continue;
            auto& route = *found->second.waypoints;
            if (route.active && !route.points.empty()) {
                const auto completed = route.points.front();
                route.points.erase(route.points.begin());
                if (completed.repeat) route.points.push_back(completed);
            }
            if (route.points.empty()) { route.active = false; continue; }
            route.active = true;
            const auto& next = route.points.front();
            auto [leg, inserted] = next_legs.try_emplace(std::pair{route.coordinator.value_or(next.key), next.key},
                PlayerCommand{{phase.tick, found->second.state.owner, next.key.sequence}, {}, next.move});
            static_cast<void>(inserted);
            leg->second.units.push_back(id);
        }
        for (auto& [key, leg] : next_legs) {
            static_cast<void>(key);
            waypoint_legs->push_back(std::move(leg));
        }
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::finish() {
    auto& minds = phase.craft_prep_.value().minds.value();
    auto& crafts = phase.staging_.value().crafts.value();
    auto& arrivals = phase.staging_.value().arrivals.value();
    auto& ledgers = phase.staging_.value().ledgers.value();
    auto& pad_requests = phase.staging_.value().pad_requests.value();
    auto& shares = phase.staging_.value().shares.value();
    auto& arrived_squadrons = phase.staging_.value().arrived_squadrons.value();
    auto& earners = phase.staging_.value().earners.value();
    auto& next_id = phase.staging_.value().next_id.value();
    const auto& frame = phase.tracked_.value().frame.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    auto& events = phase.impacts_.value().events.value();
    const auto& squadron_table = phase.impl_->motion.squadrons;
    auto& pads = phase.impl_->pad_stage.values;
    auto& construction = phase.impl_->construction_stage.values;
    const auto& table = phase.impl_->motion;
    const bool has_hunt = std::any_of(phase.impl_->abilities.profiles.begin(), phase.impl_->abilities.profiles.end(),
        [](const UnitAbilityProfile& profile) { return ability_slot(profile, AbilityKind::hunt).has_value(); });
    if (has_hunt) {
        // WAB-50..56: immutable inputs, partitioned destination decisions, ordered move commit.
        // The serial pass captures pointers only; all per-hunter service work runs in the workers.
        std::vector<const LiveUnit*> hunt_inputs;
        hunt_inputs.reserve(staged.size());
        for (const auto& [id, live] : staged) { static_cast<void>(id); hunt_inputs.push_back(&live); }
        struct HuntMove { EntityId unit{}; math::Vec3 destination{}; };
        std::vector<std::optional<HuntMove>> hunt_moves(hunt_inputs.size());
        std::vector<std::optional<core::Diagnostic>> hunt_errors(hunt_inputs.size());
        const auto& membership = phase.craft_prep_->craft_squadron.value();
        const auto selected = phase.executor.execute_phase("hunt", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, hunt_inputs.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& hunter = *hunt_inputs[index];
                if (!hunter.abilities) continue;
                const auto* profile = phase.impl_->abilities.find(hunter.state.type_id);
                const auto slot = ability_slot(*profile, AbilityKind::hunt);
                if (!slot || !hunter.abilities->slots[*slot].active) continue;
                const auto& active = hunter.abilities->slots[*slot];
                if ((phase.tick - active.started_tick) % 30 != 0) continue;
                EntityId mover = hunter.state.entity_id;
                const auto member = membership.find(mover);
                const auto container = member != membership.end() ? member->second : mover;
                const auto mind = minds.find(container);
                if (mind != minds.end()) {
                    EntityId leader{};
                    for (const auto id : mind->second.roster) {
                        if (staged.find(id) != staged.end()) { leader = id; break; }
                    }
                    if (mover != leader) continue;
                    // WAB-53 / FM-24: an arrived escort holds a fighter-idle cell;
                    // the order's escort mode alone does not mean it is moving.
                    const bool idle = mind->second.mode == SquadronMode::idle
                        || (mind->second.mode == SquadronMode::escort && mind->second.idle_cell.has_value());
                    if (!idle || mind->second.target != invalid_entity_id) continue;
                    mover = container;
                } else if (!hunter.motion || hunter.motion->kind != MotionKind::none || hunter.formation) continue;
                const auto flight = crafts.find(hunter.state.entity_id);
                if (flight != crafts.end() && (flight->second.chase != invalid_entity_id || flight->second.flipping)) continue;
                if ((hunter.combat && hunter.combat->attack_target != invalid_entity_id)
                    || phase.impl_->ability_gate(hunter, phase.tick).in_nebula || std::any_of(arrived_squadrons.begin(), arrived_squadrons.end(), [&](const Squadron& value) { return value.container == container; })
                    || arrivals.contains(container)) continue;
                const auto player = std::find_if(phase.impl_->setup.players.begin(), phase.impl_->setup.players.end(),
                    [&](const Player& value) { return value.player_id == hunter.state.owner; });
                const auto player_index = static_cast<std::size_t>(player - phase.impl_->setup.players.begin());
                const auto fogged = [&](const math::Vec3 point) {
                    return phase.impl_->fog && !phase.impl_->fog->revealed(player_index, point);
                };
                std::vector<HuntEnemy> enemies;
                for (const auto* candidate : hunt_inputs) {
                    if (!phase.impl_->is_hostile_to(hunter.state.owner, candidate->state.owner)) continue;
                    const auto* footprint = phase.impl_->motion.footprint(candidate->state.type_id);
                    if (!candidate->motion && crafts.find(candidate->state.entity_id) == crafts.end()
                        && !(footprint && footprint->locomotor)) continue;
                    const auto* enemy_profile = phase.impl_->abilities.find(candidate->state.type_id);
                    enemies.push_back({candidate->state.position, fogged(candidate->state.position), enemy_profile && enemy_profile->force_sensitive});
                    if (enemies.size() == 128) break;
                }
                // WAB-54: a craft's authored range applies even when it has no REVEAL service.
                const auto reveal_range = profile->hunt_reveal_range;
                CombatRandom random(phase.impl_->setup.seed, phase.tick, hunter.state.entity_id, 0xfffe0006U); // coordinator-reserved, WAB-54
                auto destination = hunt_destination(hunter.state.position, phase.impl_->economy.bounds, reveal_range,
                    profile->force_sensitive, enemies, fogged, random);
                if (!destination) hunt_errors[index] = destination.error();
                else hunt_moves[index] = HuntMove{mover, destination.value()};
            }
        });
        if (!selected) return selected;
        for (std::size_t index = 0; index < hunt_moves.size(); ++index) {
            if (hunt_errors[index]) return unit_failure(hunt_inputs[index]->state.entity_id, *hunt_errors[index]);
            if (!hunt_moves[index]) continue;
            const auto& move = *hunt_moves[index];
            auto& live = staged.at(move.unit);
            const CommandPayload payload = AttackMovePayload{move.destination};
            replace_order(live, payload, phase.tick);
            if (minds.find(move.unit) != minds.end()) {
                apply_squadron_order(minds.at(move.unit), payload, live.state.position, squadron_table, phase.impl_->map_box);
                if (auto spread = spread_squadrons({move.unit}); !spread) return spread;
            } else {
                const auto* footprint = table.avoidance ? tracked_footprint(table, live.state.type_id) : nullptr;
                std::optional<std::size_t> layer;
                if (footprint) layer = dynamic_layer_index(footprint->layer);
                if (tracking && layer) {
                    pending.push_back({move.unit, move.destination, std::nullopt, *layer, CommandKey{}, 0, false, {}});
                } else {
                    if (auto planned = phase.impl_->plan_order(live, MovePayload{move.destination}, frame); !planned) return planned;
                    if (layer && live.motion) {
                        if (auto submitted = submit(move.unit, live, *layer, std::nullopt); !submitted) return submitted;
                    }
                }
            }
        }
    }

    // WLU-07: an expired LURE switches off like the button (WAB-11): its squadron's move stops.
    {
        const auto& membership = phase.craft_prep_->craft_squadron.value();
        std::vector<EntityId> stops;
        for (const auto id : phase.tracked_.value().lure_ends.value()) {
            const auto member = membership.find(id);
            stops.push_back(member != membership.end() ? member->second : id);
        }
        std::sort(stops.begin(), stops.end());
        stops.erase(std::unique(stops.begin(), stops.end()), stops.end());
        for (const auto container_id : stops) {
            const auto found = staged.find(container_id);
            if (found == staged.end()) continue;
            auto& live = found->second;
            live.state.order = order_for(StopPayload{}, phase.tick);
            if (minds.find(container_id) != minds.end()) {
                apply_squadron_order(minds.at(container_id), StopPayload{}, live.state.position, squadron_table);
            } else if (live.motion) {
                if (auto stopped = phase.impl_->plan_order(live, StopPayload{}, frame); !stopped) return stopped;
                const auto* footprint = table.avoidance ? tracked_footprint(table, live.state.type_id) : nullptr;
                if (footprint) {
                    if (const auto layer = dynamic_layer_index(footprint->layer)) {
                        if (auto submitted = submit(container_id, live, *layer, std::nullopt); !submitted) return submitted;
                    }
                }
            }
        }
    }

    const bool has_lure = std::any_of(phase.impl_->abilities.profiles.begin(), phase.impl_->abilities.profiles.end(),
        [](const UnitAbilityProfile& profile) { return ability_slot(profile, AbilityKind::lure).has_value(); });
    if (has_lure) {
        // WLU-03..WLU-06: each luring craft's pulse reads the start-of-phase world and lists the
        // hostile top-level objects it lures (partitioned, one disjoint slot per craft); the orders
        // are committed serially in ascending craft order, so the last craft to pulse wins (WLU-06).
        std::vector<const LiveUnit*> lure_inputs;
        lure_inputs.reserve(staged.size());
        for (const auto& [id, live] : staged) { static_cast<void>(id); lure_inputs.push_back(&live); }
        std::vector<std::vector<EntityId>> lured(lure_inputs.size());
        const auto& membership = phase.craft_prep_->craft_squadron.value();
        const auto top_level = [&](const EntityId id) {
            const auto member = membership.find(id);
            return member != membership.end() ? member->second : id;
        };
        const auto pulsed = phase.executor.execute_phase("lure", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, lure_inputs.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& lurer = *lure_inputs[index];
                if (!lurer.abilities) continue;
                const auto& profile = *phase.impl_->abilities.find(lurer.state.type_id);
                const auto slot = ability_slot(profile, AbilityKind::lure);
                if (!slot || !lurer.abilities->slots[*slot].active || !profile.abilities[*slot].lure) continue;
                const auto& lure = *profile.abilities[*slot].lure;
                if (!lure_pulses(lure, lurer.abilities->slots[*slot].started_tick, phase.tick)) continue;
                auto& out = lured[index];
                for (const auto* candidate : lure_inputs) {
                    // WLU-04: listed exact types within the radius of the craft (3D, inclusive).
                    if (!std::binary_search(lure.target_types.begin(), lure.target_types.end(), candidate->state.type_id)
                        || !within_range(lurer.state.position, candidate->state.position, lure.radius, RangeMetric::spatial)) continue;
                    // WLU-05: a team member stands for its team; only enemies of the craft's owner.
                    const auto target = staged.find(top_level(candidate->state.entity_id));
                    if (target == staged.end()
                        || !phase.impl_->is_hostile_to(lurer.state.owner, target->second.state.owner)) continue;
                    out.push_back(target->first);
                }
                std::sort(out.begin(), out.end());
                out.erase(std::unique(out.begin(), out.end()), out.end());
            }
        });
        if (!pulsed) return pulsed;
        for (std::size_t index = 0; index < lured.size(); ++index) {
            const auto lurer = lure_inputs[index]->state.entity_id;
            const auto lurer_team = top_level(lurer);
            const auto* team_profile = staged.find(lurer_team) != staged.end()
                ? phase.impl_->combat.find(staged.at(lurer_team).state.type_id) : nullptr;
            // WCC-25: an invalid target type is never assigned.
            if (team_profile != nullptr && !team_profile->valid_target) continue;
            for (const auto target_id : lured[index]) {
                auto& target = staged.at(target_id);
                const auto mind = minds.find(target_id);
                // WLU-06: an uninterruptible move (a hyperspace arrival) and a team already
                // attacking this craft are left alone. A lone listed object outside a team is not
                // lured (none in the M2 rosters; WLU-10).
                if (arrivals.contains(target_id) || mind == minds.end()
                    || (target.state.order.kind == OrderKind::attack && target.state.order.target == lurer)) continue;
                const CommandPayload attack = AttackPayload{lurer};
                replace_order(target, attack, phase.tick);
                // WSQ-47: the team's destination names the luring craft's team.
                apply_squadron_order(minds.at(target_id), AttackPayload{lurer_team}, target.state.position, squadron_table);
            }
        }
    }

    if (!pending.empty()) {
        if (auto failed = plan_pending()) return unit_failure(failed->first, failed->second);
    }
    const auto first_pad_added = next_id;
    for (const auto& request : pad_requests) {
        Impl::EconomyStage stage{ledgers, arrivals, shares, crafts, minds, arrived_squadrons,
            phase.staging_.value().born_spawners, earners, next_id,
            pads, construction, pad_requests, phase.impl_->pad_stage, phase.impl_->construction_stage, phase.pending_economy_cues_};
        const auto result = phase.impl_->execute_economy(request, phase.tick, staged, stage, events, nullptr, true);
        if (!result) return core::Result<void>::failure(result.error());
    }
    phase.sync_radar_creations(staged, first_pad_added, next_id);
    // PC-08: a sliced search whose unit is gone or no longer waits for it (a new move, face or
    // stop, FM-10) is dropped with its copied views.
    for (auto iterator = phase.impl_->searches.begin(); iterator != phase.impl_->searches.end();) {
        const auto unit = staged.find(iterator->first);
        const bool waits = unit != staged.end() && unit->second.formation && unit->second.formation->sliced
            && unit->second.formation->frame == iterator->second.frame;
        iterator = waits ? std::next(iterator) : phase.impl_->searches.erase(iterator);
    }

    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::scripted_damage(const PlayerCommand& command, const DamagePayload* damage, const EntityId unit_id,
    const DurabilityProfile* profile, const Hit* projectile, const DamageKind kind) {
    const auto& damage_rules = phase.flights_.value().damage_rules.value();
    auto& rebuilt = phase.tracked_.value().rebuilt.value();
    auto& tracking = phase.tracked_.value().tracking.value();
    auto& staged = phase.tracked_.value().staged.value();
    auto& events = phase.impacts_.value().events.value();
    auto& killed = phase.impacts_.value().killed.value();
    const auto& table = phase.impl_->motion;
    const auto unit = staged.find(unit_id);
    if (phase.damage_blocked()) return core::Result<void>::success();
    // With damage rules the shield absorbs scripted damage first (DG-20); without, it is raw.
    // WR-33/WHE-51: privileged Lua damage bypasses arrival immunity, but keeps the take mode.
    // WHE-64: LuaDebugDamage distributes raw shares first, then also damages the leader.
    Hit routed_hit = projectile ? *projectile : Hit{damage->amount, no_type_index, false, true, true, hull_target};
    const auto routed = phase.redirect_damage(unit_id, routed_hit, [&](const EntityId recipient_id, Hit hit) -> core::Result<void> {
        if (phase.damage_blocked()) return core::Result<void>::success();
        const auto recipient = staged.find(recipient_id);
        if (recipient == staged.end() || !recipient->second.durability) return core::Result<void>::success();
        const auto* recipient_profile = phase.impl_->base_profile(recipient->second.state.owner, recipient->second.state.type_id);
        if (!recipient_profile) return core::Result<void>::success();
        auto& live = recipient->second;
        const auto hull_before = live.durability->hull;
        const auto shields_before = live.durability->shields;
        hit.take_damage_multiplier = live.take_damage_mode;
        hit.ability_armor = live.ability_armor;
        DamageOutcome redirected;
        if (damage_rules) {
            if (phase.impl_->land) hit.shield_stowed = phase.impl_->land->shield_stowed(live.state);
            const auto applied = apply_hit(*recipient_profile, *damage_rules, *live.durability, hit, phase.tick);
            if (!applied) return core::Result<void>::failure(applied.error());
            redirected = applied.value().damage;
            phase.impl_->end_depleted_defend(live, phase.tick, applied.value().storm_shield_branch);
        } else {
            redirected = apply_damage(*recipient_profile, *live.durability, hull_target,
                scale_by_mode(hit.amount, hit.take_damage_multiplier));
        }
        if (redirected.invalid_target)
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "damage target disagrees with durability state"));
        phase.impl_->track_damage(live, hull_before, shields_before);
        phase.record_damage_change(live, hull_before);
        if (redirected.unit_destroyed) {
            events.push_back(phase.destruction_event(phase.tick, EventKind::unit_destroyed, live.state, 0, command.key.player_id));
            events.back().damage_kind = kind;
            killed.push_back(live.state);
            if (const auto* footprint = table.avoidance ? held_footprint(table, live.state.type_id) : nullptr) {
                if (const auto layer = dynamic_layer_index(footprint->layer)) {
                    rebuilt[*layer] = true;
                    if (tracking) tracking->views[*layer].reset();
                } else if (footprint->layer == SpaceLayer::static_object && tracking) tracking->statics.reset();
                if (tracking) tracking->samples.erase(recipient_id);
            }
            phase.impl_->adjust_owned(live.state, false);
            staged.erase(recipient);
        }
        return core::Result<void>::success();
    });
    if (!routed) return core::Result<void>::failure(routed.error());
    if (phase.damage_blocked()) return core::Result<void>::success();
    auto outcome = DamageOutcome{};
    const auto hull_before = unit->second.durability->hull;
    const auto shields_before = unit->second.durability->shields;
    // The console `kill` (the only debug damage) keeps its whole amount: a take mode other than one would cap it at
    // max_hit_amount_whole, below a large hull (#9971). A unit that takes no damage at all (mode zero) still takes none.
    const bool console_kill = command.debug && !projectile && unit->second.take_damage_mode.raw() > 0;
    if (damage_rules != nullptr) {
        Hit hit = projectile ? *projectile : Hit{damage->amount, no_type_index, false, true, true, damage->hardpoint};
        hit.take_damage_multiplier = unit->second.take_damage_mode;
        if (console_kill) hit.bypass_take_damage_mode = true;
        hit.ability_armor = unit->second.ability_armor;
        hit.target_cannot_be_killed = unit->second.script_view && unit->second.script_view->cannot_be_killed; // SCK-01
        if (phase.impl_->land) hit.shield_stowed = phase.impl_->land->shield_stowed(unit->second.state);
        auto applied = apply_hit(*profile, *damage_rules, *unit->second.durability, hit, phase.tick);
        if (!applied) {
            const auto code = applied.error().code == diagnostic_codes::invalid_setup
                ? diagnostic_codes::invalid_setup : diagnostic_codes::worker_failure;
            return core::Result<void>::failure(detail::diagnostic(code,
                command_context(command.key) + " unit " + std::to_string(unit_id) + ": "
                    + applied.error().message));
        }
        phase.impl_->end_depleted_defend(unit->second, phase.tick, applied.value().storm_shield_branch);
        outcome = applied.value().damage;
    } else {
        outcome = apply_damage(*profile, *unit->second.durability, damage->hardpoint,
            console_kill ? damage->amount : scale_by_mode(damage->amount, unit->second.take_damage_mode));
        if (outcome.unit_destroyed && unit->second.script_view && unit->second.script_view->cannot_be_killed) {
            // SCK-01: the same rescue as apply_hit's, for a session without damage rules.
            unit->second.durability->hull = std::max(hull_before, math::Fixed::from_raw(math::Fixed::scale));
            outcome.unit_destroyed = false;
        }
    }
    if (outcome.invalid_target)
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "damage target disagrees with durability state"));
    // WCC-54/82: raw scripted damage is tracked even without the optional damage rules.
    phase.impl_->track_damage(unit->second, hull_before, shields_before);
    phase.record_damage_change(unit->second, hull_before);
    if (outcome.destroyed_hardpoint) {
        events.push_back(phase.destruction_event(
            phase.tick, EventKind::hardpoint_destroyed, unit->second.state, *outcome.destroyed_hardpoint));
    }
    if (outcome.unit_destroyed) {
        events.push_back(phase.destruction_event(phase.tick, EventKind::unit_destroyed, unit->second.state, 0, command.key.player_id));
        events.back().damage_kind = kind;
        killed.push_back(unit->second.state);
        // A tracked unit leaving its layer rebuilds it (AV-03): a later order this tick
        // plans without it (AV-15).
        if (const auto* footprint = table.avoidance ? held_footprint(table, unit->second.state.type_id) : nullptr) {
            if (const auto layer = dynamic_layer_index(footprint->layer)) {
                rebuilt[*layer] = true;
                if (tracking) tracking->views[*layer].reset();
            } else if (footprint->layer == SpaceLayer::static_object && tracking) {
                tracking->statics.reset();
            }
            if (tracking) tracking->samples.erase(unit_id);
        }
        phase.impl_->adjust_owned(unit->second.state, false);
        staged.erase(unit);
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::apply_cinematic(const PlayerCommand& command, const RetreatCinematicPayload* cinematic, const PlayerId issuer) {
    auto& events = phase.impacts_.value().events.value();
    const bool allowed = phase.impl_->retreat && phase.pending_retreat_.phase == RetreatPhase::escaping
        && phase.pending_retreat_.player == issuer && !phase.pending_outcome_ && cinematic->frame == 0;
    if (allowed) {
        // Reports never advance time, even when several arrive in one tactical frame.
        phase.pending_retreat_.playback_reported = phase.pending_retreat_.playback_reported || cinematic->playing;
        phase.pending_retreat_.playback_playing = cinematic->playing;
    }
    events.push_back(Event{phase.tick, allowed ? EventKind::order_accepted : EventKind::order_rejected,
        issuer, command.key.sequence, 0, OrderKind::retreat, allowed ? RejectReason::none : RejectReason::ability_unavailable});
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::apply_retreat(const PlayerCommand& command, const RetreatPayload* retreat, const PlayerId issuer) {
    auto& events = phase.impacts_.value().events.value();
    auto& diagnostics = phase.commands_.value().diagnostics.value();
    auto refusal = RetreatRefusal::wrong_mode;
    const bool was_idle = phase.pending_retreat_.phase == RetreatPhase::idle;
    if (phase.impl_->setup.domain == BattleDomain::space && phase.impl_->retreat) {
        auto gate = phase.impl_->retreat_gate(issuer); gate.battle_decided = phase.pending_outcome_.has_value();
        gate.story_blocked = std::binary_search(phase.story_world_.retreat_blocked.begin(), phase.story_world_.retreat_blocked.end(), issuer);
        if (retreat->action == RetreatAction::auto_resolve) diagnostics.push_back(detail::diagnostic(
            diagnostic_codes::command_rejected, "mid-battle solve requires the native interleaved death service (WAR-41/45)", {}, core::Severity::warning));
        else if (phase.impl_->retreat->flight_qualified || retreat->action == RetreatAction::cancel)
            refusal = request_retreat(phase.impl_->retreat->rules, phase.pending_retreat_, issuer, retreat->action,
            phase.tick, gate, phase.impl_->retreat_actors());
    }
    // WR-90 (#8368): at the retreat click every roster ship stops and turns in place toward the stored heading (speed 0,
    // no translation; time = angle / turn rate x the class slowdown, MV-20). A craft or squadron only turns when it is
    // already at rest. The movement hold then samples this plan each tick until the countdown ends.
    if (refusal == RetreatRefusal::none && retreat->action == RetreatAction::start && was_idle
        && phase.pending_retreat_.phase == RetreatPhase::countdown && phase.impl_->setup.campaign
        && phase.impl_->setup.campaign->retreat_heading) {
        auto& staged = phase.tracked_.value().staged.value();
        const auto& membership = phase.craft_prep_->craft_squadron.value();
        for (const auto id : phase.pending_retreat_.actors) {
            const auto found = staged.find(id);
            if (found == staged.end()) continue;
            auto& live = found->second;
            const auto* profile = phase.impl_->motion.find(live.state.type_id);
            if (!live.motion || profile == nullptr) continue;
            const bool fighter = membership.contains(id) || std::any_of(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(),
                [&](const auto& row) { return row.container == id; });
            const bool at_rest = live.speed.raw() == 0 && live.motion->kind == MotionKind::none;
            live.state.order = {}; live.formation.reset(); live.approach.reset();
            if (fighter && !at_rest) { live.motion = MotionState{}; live.speed = {}; continue; }
            const auto yaw = yaw_degrees(live.state.rotation);
            if (!yaw) return core::Result<void>::failure(yaw.error());
            auto turn = plan_face_yaw(*profile, phase.tick + 1, live.state.position, yaw.value(),
                *phase.impl_->setup.campaign->retreat_heading);
            if (!turn) return core::Result<void>::failure(turn.error());
            live.motion = std::move(turn).value();
            live.speed = {};
        }
        // Craft of a rostered squadron turn only when they are at rest at the click (WR-90): same plan with the craft's
        // own turn rate and no slowdown; the movement phase samples it. A moving craft ignores the heading.
        const auto& views = phase.craft_prep_->craft_views.value();
        for (const auto id : phase.pending_retreat_.actors) for (const auto& row : phase.impl_->squadrons) {
            if (row.container != id) continue;
            for (const auto member : row.members) {
                const auto view = std::find_if(views.begin(), views.end(), [&](const auto& v) { return v.id == member; });
                const auto craft = staged.find(member);
                if (view == views.end() || view->profile == nullptr || craft == staged.end()) continue;
                if (view->state.velocity != math::Vec3{}) continue;
                const auto yaw = yaw_degrees(craft->second.state.rotation);
                if (!yaw) return core::Result<void>::failure(yaw.error());
                const auto craft_profile = craft_turn_profile(*view->profile);
                auto turn = plan_face_yaw(craft_profile, phase.tick + 1, craft->second.state.position, yaw.value(),
                    *phase.impl_->setup.campaign->retreat_heading);
                if (!turn) return core::Result<void>::failure(turn.error());
                craft->second.motion = std::move(turn).value();
            }
        }
    }
    events.push_back(Event{phase.tick, refusal == RetreatRefusal::none ? EventKind::order_accepted : EventKind::order_rejected,
        issuer, command.key.sequence, 0, OrderKind::retreat,
        refusal == RetreatRefusal::none ? RejectReason::none : RejectReason::ability_unavailable});
    if (refusal != RetreatRefusal::none) diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
        "campaign retreat refused: " + std::to_string(static_cast<unsigned>(refusal)), {}, core::Severity::warning));
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::apply_beacon(const PlayerCommand& command, const BeaconPayload* beacon, const PlayerId issuer) {
    auto& events = phase.impacts_.value().events.value();
    const bool allowed = place_beacon_record(phase.impl_->setup.beacon_rules, phase.beacons_, issuer, *beacon, phase.tick,
        command.key.sequence);
    events.push_back(Event{phase.tick, allowed ? EventKind::order_accepted : EventKind::order_rejected,
        issuer, command.key.sequence, invalid_entity_id, OrderKind::beacon,
        allowed ? RejectReason::none : RejectReason::beacon_unavailable});
    return core::Result<void>::success();
}

namespace {

// LZ-03, TL-10, TL-13: a script teleport (this host runs space battles only) lands an object on the point raised by
// its own type's Layer_Z_Adjust, as every direct position setter does; a type without one keeps the point's height.
core::Result<math::Vec3> raised_by_own_height(const EconomyRules& economy, const TypeId type, math::Vec3 point) {
    if (const auto* footprint = economy.footprint_of(type); footprint != nullptr) {
        const auto z = math::add(point.z, footprint->layer_z);
        if (!z) return core::Result<math::Vec3>::failure(z.error());
        point.z = z.value();
    }
    return core::Result<math::Vec3>::success(point);
}

} // namespace

// Lua Teleport_And_Face: the unit lands on the target's position, raised by its own height, with the target's facing
// and stops there; a dead unit or target, a squadron container or a craft (which fly by their squadron) is skipped.
core::Result<void> session_detail::Tick::PlanLanes::scripted_teleport(const ScriptTeleportPayload& teleport, const EntityId unit_id) {
    auto& staged = phase.tracked_.value().staged.value();
    const auto found = staged.find(unit_id);
    const auto target = staged.find(teleport.target);
    if (found == staged.end() || target == staged.end() || unit_id == teleport.target) return core::Result<void>::success();
    const auto point = raised_by_own_height(phase.impl_->economy, found->second.state.type_id, target->second.state.position);
    if (!point) return core::Result<void>::failure(point.error());
    const math::Quat facing = target->second.state.rotation;
    return place_scripted(unit_id, point.value(), &facing);
}

// Lua Teleport(position): the unit lands on the point (z included) raised by its own height, keeping its own facing,
// and stops there; a dead unit or a craft (which flies by its squadron) is skipped. A squadron container moves with
// every member keeping its offset from the container (docs/behaviour/walks/squadrons.md, Lua Teleport on a team): the
// container's raised point plus the offset, raised again by the craft's own height. Garrisons are a land-battle
// concept and this host runs space battles only, so there is no garrison to leave. With a facing (Lua Teleport_And_Face
// onto a map marker, TL-10) the unit also takes the facing; the members of a squadron keep theirs.
core::Result<void> session_detail::Tick::PlanLanes::scripted_teleport_position(const ScriptTeleportPositionPayload& teleport, const EntityId unit_id) {
    auto& staged = phase.tracked_.value().staged.value();
    const auto& economy = phase.impl_->economy;
    const auto row = std::find_if(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(),
        [&](const auto& candidate) { return candidate.container == unit_id; });
    const auto found = staged.find(unit_id);
    const math::Quat* facing = teleport.facing ? &*teleport.facing : nullptr;
    if (found == staged.end()) return core::Result<void>::success();
    const auto base = raised_by_own_height(economy, found->second.state.type_id, teleport.position);
    if (!base) return core::Result<void>::failure(base.error());
    if (row == phase.impl_->squadrons.end()) return place_scripted(unit_id, base.value(), facing, false);
    const auto old_position = found->second.state.position;
    const std::vector<EntityId> members = row->members;
    if (auto placed = place_scripted(unit_id, base.value(), facing, true); !placed) return placed;
    std::optional<math::Vec3> leader_point;
    for (const auto member : members) {
        if (member == unit_id) continue; // a lone fighter is its own container (WHE-SQ-02) and already stands on its point
        const auto craft = staged.find(member);
        if (craft == staged.end()) continue;
        const math::Vec3 offset{craft->second.state.position.x, craft->second.state.position.y, craft->second.state.position.z};
        const auto dx = math::subtract(offset.x, old_position.x), dy = math::subtract(offset.y, old_position.y),
            dz = math::subtract(offset.z, old_position.z);
        if (!dx || !dy || !dz) return core::Result<void>::failure(!dx ? dx.error() : !dy ? dy.error() : dz.error());
        const auto nx = math::add(base.value().x, dx.value()), ny = math::add(base.value().y, dy.value()),
            nz = math::add(base.value().z, dz.value());
        if (!nx || !ny || !nz) return core::Result<void>::failure(!nx ? nx.error() : !ny ? ny.error() : nz.error());
        const auto point = raised_by_own_height(economy, craft->second.state.type_id, math::Vec3{nx.value(), ny.value(), nz.value()});
        if (!point) return core::Result<void>::failure(point.error());
        if (auto placed = place_scripted(member, point.value(), nullptr, true); !placed) return placed;
        if (!leader_point) leader_point = point.value();
    }
    // WSQ-58, TL-13: the teleported squadron stops where it lands. Its hold is its leader's own new point (FM-20), the
    // formation base is the container's, and it gives up the idle and combat cells of the place it left.
    auto& minds = phase.craft_prep_.value().minds.value();
    if (minds.find(unit_id) != minds.end()) {
        auto& mind = minds.at(unit_id);
        const auto hold = leader_point.value_or(base.value());
        apply_squadron_order(mind, StopPayload{}, hold, phase.impl_->motion.squadrons);
        mind.anchor = hold;
        if (mind.formation) mind.formation->base_position = base.value();
        mind.cell.reset();
        mind.joined = false;
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::place_scripted(const EntityId unit_id, const math::Vec3& position, const math::Quat* rotation, const bool squadron_part) {
    auto& staged = phase.tracked_.value().staged.value();
    const auto& frame = phase.tracked_.value().frame.value();
    const auto& table = phase.impl_->motion;
    const auto found = staged.find(unit_id);
    if (found == staged.end()) return core::Result<void>::success();
    if (!squadron_part && phase.impl_->squadrons.end() != std::find_if(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(),
            [&](const auto& row) { return row.container == unit_id
                || std::find(row.members.begin(), row.members.end(), unit_id) != row.members.end(); }))
        return core::Result<void>::success();
    auto& live = found->second;
    live.state.position = position;
    if (rotation != nullptr) live.state.rotation = *rotation;
    live.state.order = order_for(StopPayload{}, phase.tick);
    live.waypoints.reset(); // as an ordinary Stop: no queued leg is flown from the new place
    live.speed = math::Fixed{};
    if (live.motion) {
        if (auto stopped = phase.impl_->plan_order(live, StopPayload{}, frame); !stopped) return stopped;
    }
    // The unit's predicted path is gone: its avoidance layer rebuilds from this frame.
    if (const auto* footprint = table.avoidance ? held_footprint(table, live.state.type_id) : nullptr) {
        if (const auto layer = dynamic_layer_index(footprint->layer)) {
            auto& rebuilt = phase.tracked_.value().rebuilt.value();
            auto& tracking = phase.tracked_.value().tracking.value();
            rebuilt[*layer] = true;
            if (tracking) {
                tracking->views[*layer].reset();
                tracking->samples.erase(unit_id);
            }
        } else if (footprint->layer == SpaceLayer::static_object) {
            auto& tracking = phase.tracked_.value().tracking.value();
            if (tracking) tracking->statics.reset();
        }
    }
    return core::Result<void>::success();
}

// Lua Cinematic_Hyperspace_In(frames): the unit joins the hyperspace arrival lane at its own position and facing. The
// retail locomotor starts its arrival sequence with its move counter at 25 minus the argument and advances it a frame at
// a time to the sequence's end at 150; below 25 the object stays hidden and in place. The shared arrival state is that
// sequence, so the unit starts at arrival frame 25 minus the rounded argument, and an argument past 25 holds it at frame 0
// for the rest. A dead unit, an object that cannot move, a unit already arriving, a squadron container and a craft (which
// fly by their squadron) are skipped.
core::Result<void> session_detail::Tick::PlanLanes::scripted_hyperspace_in(const ScriptHyperspaceInPayload& hyperspace, const EntityId unit_id) {
    auto& staged = phase.tracked_.value().staged.value();
    auto& arrivals = phase.staging_.value().arrivals.value();
    const auto found = staged.find(unit_id);
    if (found == staged.end() || !found->second.motion || arrivals.contains(unit_id)) return core::Result<void>::success();
    if (phase.impl_->squadrons.end() != std::find_if(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(),
            [&](const auto& row) { return row.container == unit_id
                || std::find(row.members.begin(), row.members.end(), unit_id) != row.members.end(); }))
        return core::Result<void>::success();
    auto& live = found->second;
    const auto direction = facing_direction(live.state.rotation);
    if (!direction) return core::Result<void>::failure(direction.error());
    const auto frames = std::min(hyperspace.frames, script_arrival_delay_max);
    auto arrival = ArrivalState{frames >= 25U ? 0U : 25U - frames, live.state.position, direction.value(), true};
    arrival.hold = frames > 25U ? frames - 25U : 0U;
    const auto start = arrival_position(arrival);
    if (!start) return core::Result<void>::failure(start.error());
    live.state.position = start.value();
    live.state.order = order_for(StopPayload{}, phase.tick);
    live.speed = math::Fixed{};
    if (live.motion) {
        if (auto stopped = phase.impl_->plan_order(live, StopPayload{}, phase.tracked_.value().frame.value()); !stopped) return stopped;
    }
    // WR-39, TL-29: the arrival switches the reveal service off once more, from the counter as it stands (never below zero).
    if (live.script_view && live.script_view->reveal_disable_count < 0) {
        live.script_view->reveal_disable_count = 0;
        if (!live.script_view->any()) live.script_view.reset();
    }
    arrivals.emplace(unit_id, arrival);
    return core::Result<void>::success();
}

// Lua Hyperspace_Away (TL-22): the unit drops its order and its path, leaves an arrival it is still flying, and flies out; a
// second call starts the flight again. A link once cut stays cut. A dead unit and a squadron container (whose locomotor does
// nothing with the call; its craft each take their own) are skipped. A solo fighter's flight group (WHE-SQ-02) is the craft itself,
// whose own locomotor flies out.
core::Result<void> session_detail::Tick::PlanLanes::scripted_hyperspace_away(const ScriptDespawnPayload& despawn, const EntityId unit_id) {
    auto& staged = phase.tracked_.value().staged.value();
    auto& staging = phase.staging_.value();
    const auto found = staged.find(unit_id);
    if (found == staged.end()) return core::Result<void>::success();
    const auto is_container = [&](const auto& row) {
        return row.container == unit_id && !(row.members.size() == 1 && row.members.front() == unit_id);
    };
    if (std::any_of(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(), is_container)
        || std::any_of(staging.arrived_squadrons->begin(), staging.arrived_squadrons->end(), is_container))
        return core::Result<void>::success();
    auto& live = found->second;
    staging.arrivals->erase(unit_id);
    live.state.order = order_for(StopPayload{}, phase.tick);
    live.speed = math::Fixed{};
    live.formation.reset();
    live.approach.reset();
    if (live.motion) {
        if (auto stopped = phase.impl_->plan_order(live, StopPayload{}, phase.tracked_.value().frame.value()); !stopped) return stopped;
    }
    auto& departure = staging.departures.try_emplace(unit_id, DepartureState{departure_frames, true}).first->second;
    departure.frames_left = departure_frames;
    departure.keep_link = departure.keep_link && despawn.keep_link;
    return core::Result<void>::success();
}

// Lua Cancel_Hyperspace (TL-17): a unit in its hyperspace arrival sequence leaves it at once and stands, stopped, at the
// sequence's exit point, shown (a script Hide(true) clears too). Any other unit, a dead one, a squadron container and a craft
// (which fly by their squadron) are skipped, as for Cinematic_Hyperspace_In.
core::Result<void> session_detail::Tick::PlanLanes::scripted_cancel_hyperspace(const EntityId unit_id) {
    auto& staged = phase.tracked_.value().staged.value();
    auto& arrivals = phase.staging_.value().arrivals.value();
    const auto found = staged.find(unit_id);
    const auto arriving = arrivals.find(unit_id);
    if (found == staged.end() || arriving == arrivals.end()) return core::Result<void>::success();
    const auto& eligible = phase.impl_->motion.hyperspace_cancel_types;
    if (!std::binary_search(eligible.begin(), eligible.end(), found->second.state.type_id))
        return core::Result<void>::success();
    if (phase.impl_->squadrons.end() != std::find_if(phase.impl_->squadrons.begin(), phase.impl_->squadrons.end(),
            [&](const auto& row) { return row.container == unit_id
                || std::find(row.members.begin(), row.members.end(), unit_id) != row.members.end(); }))
        return core::Result<void>::success();
    auto& live = found->second;
    live.state.position = arriving->second.exit;
    clear_script_hide(live); // TL-17: the cancel shows the model
    live.state.order = order_for(StopPayload{}, phase.tick);
    live.speed = math::Fixed{};
    if (live.motion) {
        if (auto stopped = phase.impl_->plan_order(live, StopPayload{}, phase.tracked_.value().frame.value()); !stopped) return stopped;
    }
    arrivals.erase(arriving);
    return core::Result<void>::success();
}

// Lua Change_Owner: each listed unit and the rest of its squadron (the retail call walks the team both ways) move to the
// new owner through the shared ownership transfer: order, path and targets drop, hull and shield percentages are kept,
// the ownership census, the victory and radar bookkeeping and the population share follow. A dead unit, a unit that
// already belongs to the player, or a player that is not in this battle is skipped silently.
core::Result<void> session_detail::Tick::PlanLanes::scripted_change_owner(const ScriptChangeOwnerPayload& change, const std::vector<EntityId>& units) {
    auto& staged = phase.tracked_.value().staged.value();
    auto& events = phase.impacts_.value().events.value();
    const auto& setup_players = phase.impl_->setup.players;
    const bool known = change.owner == phase.impl_->economy.pads.neutral || std::any_of(setup_players.begin(), setup_players.end(),
        [&](const auto& player) { return player.player_id == change.owner; });
    if (!known) return core::Result<void>::success();
    // id -> controller root (the squadron container for the container and every member, whatever the listing order; the
    // unit itself otherwise), ascending ID. Script commands are sparse, so the linear squadron scan per listed unit is fine.
    std::map<EntityId, EntityId> roots;
    const auto add_group = [&](const EntityId container, const std::vector<EntityId>& members) {
        roots.insert_or_assign(container, container);
        for (const auto member : members) roots.insert_or_assign(member, container);
    };
    const auto& born = phase.staging_->arrived_squadrons.value();
    for (const auto id : units) {
        bool grouped = false;
        for (const auto& row : phase.impl_->squadrons)
            if (row.container == id || std::find(row.members.begin(), row.members.end(), id) != row.members.end()) { add_group(row.container, row.members); grouped = true; }
        for (const auto& row : born)
            if (row.container == id || std::find(row.members.begin(), row.members.end(), id) != row.members.end()) { add_group(row.container, row.members); grouped = true; }
        if (!grouped) roots.emplace(id, id);
    }
    std::map<EntityId, TypeId> containers;
    auto& ledgers = phase.staging_->ledgers.value();
    for (const auto& account : ledgers) for (const auto& held : account.completed) {
        const auto host = staged.find(held.station);
        if (host != staged.end()) containers.emplace(held.station, host->second.state.type_id);
    }
    std::vector<CombatBonuses> categories(phase.impl_->bonus_categories.size());
    for (const auto& [id, root] : roots) {
        const auto found = staged.find(id);
        if (found == staged.end() || found->second.state.owner == change.owner) continue;
        auto& live = found->second;
        const auto before = live.state;
        const auto bonuses = phase.impl_->command_bonuses_for(live, phase.impl_->command_ledger, ledgers, containers,
            categories, nullptr, true, change.owner);
        if (auto changed = phase.impl_->transfer_owner(live, change.owner, bonuses, root); !changed) return changed;
        phase.impl_->adjust_owned(before, false);
        phase.impl_->adjust_owned(live.state, true);
        if (phase.staging_->shares) {
            const auto share = phase.staging_->shares.value().find(id);
            if (share != phase.staging_->shares.value().end()) share->second.owner = change.owner;
        }
        // A planetary weapon's burst and target were chosen for the previous owner: the burst ends here (unverified
        // against the original, the least visible choice: nothing fires for the old owner's target). A targeted
        // ability in progress is switched off with its target.
        if (const auto special = phase.special_weapons_.find(id); special != phase.special_weapons_.end()) {
            special->second.target = invalid_entity_id;
            special->second.pulses_left = 0;
        }
        if (live.abilities) if (const auto* profile = phase.impl_->abilities.find(live.state.type_id))
            for (std::size_t slot = 0; slot < live.abilities->slots.size() && slot < profile->abilities.size(); ++slot) {
                auto& state = live.abilities->slots[slot];
                if (state.target == invalid_entity_id) continue;
                static_cast<void>(deactivate_ability(profile->abilities[slot], state, phase.tick,
                    AbilityEndCause::owner_changed));
                state.target = invalid_entity_id;
            }
        // The named-ability locks and the special-weapon latch are per owner: publish this unit's hardpoint gates for the
        // new owner, as the upgrade replacement does. The old owner keeps the latch it already had, as after a death.
        phase.publish_special_hardpoints(live);
        phase.track_victory_change(&before, &live.state, true);
        events.push_back(Event{phase.tick, EventKind::object_owner_changed, change.owner, before.owner, id});
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::PlanLanes::apply_reveal(const PlayerCommand& command, const RevealAllPayload* reveal, const PlayerId issuer) {
    auto& events = phase.impacts_.value().events.value();
    phase.pending_reveals_.push_back({reveal->player, reveal->restore});
    events.push_back(Event{phase.tick, EventKind::order_accepted, issuer, command.key.sequence,
        invalid_entity_id, OrderKind::reveal_all});
    return core::Result<void>::success();
}

// V-25: a script's local reveal or its undo joins the tick's reveal changes in command order.
core::Result<void> session_detail::Tick::PlanLanes::apply_local_reveal(const PlayerCommand& command,
    const ScriptFogRevealPayload& reveal, const PlayerId issuer) {
    auto& events = phase.impacts_.value().events.value();
    phase.pending_reveals_.push_back(FogRevealChange{reveal.player, false, reveal.handle, reveal.undo, reveal.x, reveal.y,
        reveal.inner, reveal.outer});
    events.push_back(Event{phase.tick, EventKind::order_accepted, issuer, command.key.sequence,
        invalid_entity_id, OrderKind::script_fog_reveal});
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical
