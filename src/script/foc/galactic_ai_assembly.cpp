#include "ai_engine_internal.hpp"
#include "fleet_assembly.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_world.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>

namespace eawr::script::foc::ai {
using namespace engine_internal;
namespace {
template<class T> T required(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void required(core::Result<void> result) {
    if (!result) throw std::runtime_error(result.error().message);
}
} // namespace

void Engine::return_unjoined_actor(PlayerAi& player, const BuildTask& task) {
    if (task.joined || !task.object) return;
    const auto* force = taskforce(task.taskforce);
    const auto* running = force ? plan(force->plan) : nullptr;
    if (!running) return;
    native_records_changed(player.player, {14});
    player.assigned.erase(task.object);
    release_claim(player, running->goal, task.object);
    return_galactic_actor(*force, task.object);
}

// End all outstanding work, including siblings still waiting for a purchase or departure.
// The caller owns the notice policy. Keep completed tasks as the block's history.
void Engine::end_galactic_assembly(PlayerAi& player, TaskForce& force, sim::EntityId lost) {
    const auto write = native_record_scope();
    native_records_changed(player.player, {4, 14});
    native_record_changed(player.player, 21, force.id);
    fail_galactic_assembly_members(force, std::nullopt);
    for (auto& task : player.tasks) {
        if (task.taskforce != force.id || task.finished) continue;
        if (task.galactic_assembly != BuildTask::GalacticAssembly::none) {
            return_unjoined_actor(player, task);
            task.galactic_assembly = BuildTask::GalacticAssembly::failed;
        } else if (task.source == 2 && task.completion) {
            auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
            if (!actions) throw std::runtime_error("assembly cancellation requires the native producer");
            required(actions->finish_task(task.completion, false));
            task.completion = task.associated_producer = 0;
        }
        task.request_planet = task.request_until = task.request_order = 0;
        task.finished = task.failed = true;
        task.state_entered = static_cast<std::uint64_t>(frame_);
    }
    const auto goal = plan(force.plan)->goal;
    for (const auto unit : force.units) {
        player.assigned.erase(unit);
        release_claim(player, goal, unit);
        if (unit != lost) return_galactic_actor(force, unit);
    }
    // Empty vectors identify older saves. Keep the consumed slots so recovery
    // cannot recreate requests from the history of a released force.
    force.recover_galactic_types(player.tasks);
    std::fill(force.types.begin(), force.types.end(), 0);
    force.units.clear();
    force.last_target.clear();
    force.galactic_fleet = 0;
    mark_native_state_changed();
    mark_galactic_tasks_changed();
}

void Engine::service_galactic_assembly(PlayerAi& player) {
    auto taskforces_ = all_taskforces();
    const auto native_record_write = native_record_scope();
    using Phase = BuildTask::GalacticAssembly;
    using Kind = galactic_ai::ActionKind;
    auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
    const auto now = static_cast<std::uint64_t>(frame_);
    const auto change = [&](BuildTask& task, Phase phase) {
        native_records_changed(player.player, {4});
        task.galactic_assembly = phase; task.state_entered = now;
        task.finished = phase == Phase::complete || phase == Phase::failed;
        task.failed = phase == Phase::failed;
        mark_native_state_changed();
        mark_galactic_tasks_changed();
    };
    // WGA-351/485: every task that fails tells its TaskForce, and only itself: the others go on to the stage and form the group.
    // `tell` is false for a dropped goal and for a joined unit that was lost: the TaskForce hears Unit_Destroyed for that one.
    const auto fail = [&](BuildTask& task, bool tell = true) {
        if (task.galactic_assembly_request) {
            required(actions->retire_movement(task.galactic_assembly_request));
            task.galactic_assembly_request = 0;
        }
        change(task, Phase::failed);
        return_unjoined_actor(player, task);
        if (tell) signal_production_failed(player, task);
    };
    // WGA-351: a unit destroyed before it joined, or a built one whose fleet retreated: nothing else moves it before its departure.
    if (actions) for (auto& task : player.tasks) {
        if (task.joined || (task.galactic_assembly != Phase::waiting && task.galactic_assembly != Phase::countdown)) continue;
        const auto* force = taskforce(task.taskforce); const auto* running = force ? plan(force->plan) : nullptr;
        if (!running || !galactic_goal(player.player, running->goal)) continue;
        const auto location = actions->assembly_location(player.player, task.object);
        if (!location || (task.source == 2 && location->transit)) fail(task);
    }
    // WGA-485 / GFC-A11: this is work inside the admitted execution turn.
    // Readiness precedes launch/separation and the countdown belongs to a
    // TaskForce, not a planet, type, player-global timer or arrival deadline.
    std::map<std::uint64_t, std::vector<BuildTask*>> synchronized;
    for (const auto& task : player.tasks) if (task.galactic_assembly == Phase::waiting)
        synchronized.try_emplace(task.taskforce);
    if (!synchronized.empty()) for (auto& task : player.tasks) if (!task.finished)
        if (const auto group = synchronized.find(task.taskforce); group != synchronized.end()) group->second.push_back(&task);
    for (auto& [force_id, tasks] : synchronized) {
        (void)force_id;
        if (!std::all_of(tasks.begin(), tasks.end(), [](const auto* task) {
            return task->galactic_assembly == Phase::waiting;
        })) continue;
        const auto* force = taskforce(tasks.front()->taskforce);
        const auto* running = force ? plan(force->plan) : nullptr;
        if (!running || !galactic_goal(player.player, running->goal)) continue;
        if (!actions || !galactic_stage_speed_) throw std::runtime_error("synchronized staging requires its data-defined speed reader");
        const auto* world = dynamic_cast<const GalacticWorld*>(host_->ai_world.get());
        const auto snapshot = actions->snapshot();
        if (!world || !world->execution_available() || !snapshot)
            throw std::runtime_error("synchronized staging requires the cached execution path owner");
        Real longest{};
        std::erase_if(tasks, [&](auto* task) {
            const auto location = actions->assembly_location(player.player, task->object);
            const auto speed = required(galactic_stage_speed_(player.player, *snapshot, task->type));
            if (!location || location->transit || !(Real{} < speed)) { fail(*task); return true; }
            Real distance{};
            if (location->planet != task->staging) {
                const auto* route = world->execution_route(player.player, location->planet, task->staging);
                if (!route) throw std::runtime_error("synchronized staging cached route unavailable");
                // WGA-136: an explicitly empty route still has a decoded cost;
                // this estimate never manufactures an ordinary movement route.
                distance = route->distance;
            }
            task->galactic_stage_seconds = to_single(distance / speed);
            longest = std::max(longest, task->galactic_stage_seconds);
            return false;
        });
        if (tasks.empty()) continue;
        // Retail raises, rather than overwrites, every retained same-force copy.
        for (auto& task : player.tasks) if (task.synchronized_staging && !task.finished && task.taskforce == tasks.front()->taskforce)
            task.galactic_stage_remaining = std::max(task.galactic_stage_remaining, longest);
        for (auto* task : tasks) {
            task->galactic_stage_tick = now;
            change(*task, Phase::countdown);
        }
        record(running, player.player, "assembly_sync_started", std::to_string(tasks.front()->block));
    }
    std::map<std::uint64_t, std::vector<BuildTask*>> groups;
    for (auto& task : player.tasks) {
        if (task.galactic_assembly == Phase::none) continue;
        if (!actions) throw std::runtime_error("galactic assembly lost its native owner");
        if (task.finished) continue;
        const auto* force = taskforce(task.taskforce);
        const auto* running = force ? plan(force->plan) : nullptr;
        if (!running || !galactic_goal(player.player, running->goal)) { fail(task, false); continue; }
        if (task.galactic_assembly == Phase::waiting) continue;
        if (task.galactic_assembly == Phase::countdown) {
            if (task.galactic_stage_tick == now) continue;
            // WGA-485: the debug-build execution delay is three logical ticks (0.1 s).
            // One admitted service subtracts once, even after a long gap; no
            // elapsed-wall-time catch-up and no render-rate dependency.
            task.galactic_stage_remaining = to_single(task.galactic_stage_remaining - to_single(real(3) / real(fps)));
            task.galactic_stage_tick = now;
            native_records_changed(player.player, {4}); mark_native_state_changed();
            if (task.galactic_stage_seconds < task.galactic_stage_remaining) continue;
            record(running, player.player, "assembly_sync_released", std::to_string(task.object));
            if (task.galactic_stage_remaining <= Real{})
                record(running, player.player, "assembly_sync_expired", std::to_string(task.object));
            const auto prepared = required(actions->prepare_assembly_actor(player.player, task.object));
            if (!prepared.admitted) { fail(task); continue; }
            auto& retained = taskforces_.at(task.taskforce);
            if (retained.units.empty() || !retained.galactic_fleet) retained.galactic_fleet = prepared.request;
            join_force(retained, task.object);
            retained.had_units = task.joined = true;
            native_record_changed(player.player, 21, retained.id);
            change(task, Phase::assigned);
            continue;
        }
        if (task.galactic_assembly == Phase::assigned && task.state_entered < now) {
            const auto location = actions->assembly_location(player.player, task.object);
            if (!location || location->transit || !location->fleet) { fail(task, location.has_value()); continue; }
            if (location->planet == task.staging) { change(task, Phase::staged); continue; }
            const auto snapshot = actions->snapshot();
            const auto stealth = galactic_stage_combat_skip_
                ? required(galactic_stage_combat_skip_(player.player, *snapshot, task.object))
                : required(snapshot->actor_combat_skip(task.object));
            galactic_ai::ActionRequest move;
            move.kind = Kind::move; move.player = player.player; move.plan = running->id;
            move.taskforce = task.taskforce; move.block = task.block;
            move.object = location->fleet; move.target = task.staging; move.members = {task.object};
            move.reach = stealth ? galactic_ai::MovementReach::any : task.synchronized_staging
                ? galactic_ai::MovementReach::enemy_undefended : galactic_ai::MovementReach::friendly_only;
            const auto admitted = required(actions->admit(move));
            if (!admitted.admitted || !admitted.request) { fail(task); continue; }
            task.galactic_assembly_request = admitted.request;
            change(task, Phase::moving);
        } else if (task.galactic_assembly == Phase::moving) {
            const auto moved = required(actions->poll_movement(task.galactic_assembly_request, !force->units.empty()));
            if (!moved.finished) {
                const auto location = actions->assembly_location(player.player, task.object);
                // A conflict return can leave this block with no resumable hop.
                // In-flight hops and live conflict waits stay pending.
                if (!moved.advance_requested && !moved.conflict_location
                    && (!location || !location->transit)) fail(task, location.has_value());
                continue;
            }
            required(actions->retire_movement(task.galactic_assembly_request));
            task.galactic_assembly_request = 0;
            const auto location = actions->assembly_location(player.player, task.object);
            if (!location || location->transit || location->planet != task.staging) {
                if (task.synchronized_staging) change(task, Phase::complete);
                else fail(task, location.has_value());
                continue;
            }
            // Retail arrival can land a transport before the later coordinated
            // all-task wait launches it again for final orbital formation.
            required(actions->land_assembly_arrival(player.player, task.object));
            // Report the fleet emptied by landing now, then hand off before the next barrier.
            if (location->fleet && location->fleet == force->galactic_fleet && !actions->movement_actor_exists(location->fleet)) {
                auto& retained = taskforces_.at(task.taskforce);
                emit_call(*running, retained, "Fleet_Destroyed", {});
                native_record_changed(player.player, 21, retained.id);
                retained.galactic_fleet = 0;
                for (const auto member : retained.units)
                    if (const auto fleet = actions->containing_fleet(player.player, member)) { retained.galactic_fleet = *fleet; break; }
            }
            change(task, Phase::staged);
        }
    }
    // The members that still count: a failed one no longer holds the others up, and the last one waited for lets them form at once.
    for (auto& task : player.tasks)
        if (task.galactic_assembly != Phase::none && !task.finished) groups[task.block].push_back(&task);
    for (auto& [block_id, tasks] : groups) {
        auto& force = taskforces_.at(tasks.front()->taskforce);
        const auto* running = plan(force.plan);
        // The stock existing-force route is all source0. A caller with other
        // producers must wait for their real results before force formation.
        if (std::any_of(player.tasks.begin(), player.tasks.end(), [&](const auto& task) {
            return task.block == block_id && task.galactic_assembly == Phase::none && !task.finished;
        })) continue;
        const bool staged = std::all_of(tasks.begin(), tasks.end(), [&](const auto* task) {
            return task->galactic_assembly == Phase::staged && task->state_entered < now;
        });
        const bool orbital = std::all_of(tasks.begin(), tasks.end(), [&](const auto* task) {
            return task->galactic_assembly == Phase::orbital && task->state_entered < now;
        });
        if (!staged && !orbital) continue;
        std::erase_if(tasks, [&](auto* task) {
            const auto location = actions->assembly_location(player.player, task->object);
            if (!location || location->transit || location->planet != task->staging) { fail(*task, location.has_value()); return true; }
            const bool ready = staged ? !location->landed || required(actions->prepare_assembly_actor(player.player, task->object, false)).admitted
                : location->fleet != 0;
            if (!ready) fail(*task);
            return !ready;
        });
        if (tasks.empty()) continue;
        if (staged) {
            for (auto* task : tasks) change(*task, Phase::orbital);
            continue;
        }
        galactic_ai::ActionRequest form;
        // WGA-227 formation visits the full retained roster; readiness/launch
        // above belongs to this production block's actors only. A member that failed, or
        // that is not at the stage whatever became of its task (a synchronized one can stop elsewhere without
        // failing), stays with the plan but has no part in this fleet: fleets at different places cannot be merged.
        form.kind = Kind::regroup; form.player = player.player; form.plan = running->id;
        form.taskforce = force.id; form.block = block_id; form.members = force.units;
        const auto stage = tasks.front()->staging;
        std::erase_if(form.members, [&](sim::EntityId member) {
            const auto location = actions->assembly_location(player.player, member);
            if (!location || location->transit || location->planet != stage) return true;
            const auto latest = std::find_if(player.tasks.rbegin(), player.tasks.rend(), [&](const BuildTask& task) {
                return task.taskforce == force.id && task.object == member; });
            return latest != player.tasks.rend() && latest->galactic_assembly == Phase::failed;
        });
        // WGA-227: the others merge into the TaskForce's own fleet. Without one at the stage, or when only members that are left out
        // are in it, the request names none and the first member's fleet takes the others.
        if (!form.members.empty() && force.galactic_fleet) {
            const auto own = actions->assembly_location(player.player, force.galactic_fleet);
            const auto holds_any = [&](const std::vector<sim::EntityId>& members) {
                return std::any_of(members.begin(), members.end(), [&](const auto member) {
                    return actions->containing_fleet(player.player, member) == force.galactic_fleet; });
            };
            if (own && own->fleet == force.galactic_fleet && !own->transit && own->planet == stage
                && (holds_any(form.members) || !holds_any(force.units))) form.object = force.galactic_fleet;
        }
        const auto formed = required(actions->admit(form));
        native_record_changed(player.player, 21, force.id);
        force.galactic_fleet = formed.admitted ? formed.request : 0;
        if (!force.galactic_fleet) for (const auto member : form.members)
            if (const auto fleet = actions->containing_fleet(player.player, member)) { force.galactic_fleet = *fleet; break; }
        if (!formed.admitted || !formed.request) { for (auto* task : tasks) fail(*task); continue; } // no fleet for any of them
        for (auto* task : tasks) change(*task, Phase::complete);
        record(running, player.player, "assembled", force.name + " fleet " + std::to_string(force.galactic_fleet));
    }
}

} // namespace eawr::script::foc::ai

namespace eawr::script::foc {
std::optional<std::string> fleet_assembly_argument_error(const authoritative::ValueList& args) {
    if (args.size() != 1) return "Assemble_Fleet -- invalid number of parameters. Expected 1, got " + std::to_string(args.size()) + ".";
    const auto* list = std::get_if<std::vector<authoritative::Value>>(&args[0].data);
    if (!list) return "Assemble_Fleet -- invalid type for parameter 1. Expected lua table of units.";
    if (list->empty()) return "Assemble_Fleet -- table of units to assemble is empty.";
    return std::nullopt;
}
// WST-98: each element is placed by its container, in list order: a unit of a fleet puts that fleet in play, a fleet is in play itself,
// a planet takes no part, and a landed unit is lifted into orbit, into the fleet in play or else a new one.
core::Result<std::optional<sim::galactic::FleetId>> assemble_fleet(FleetAssemblyWorld& world, const authoritative::ValueList& args) {
    using Result = core::Result<std::optional<sim::galactic::FleetId>>;
    const auto refuse = [](std::string message) {
        core::Diagnostic error; error.code = std::string(authoritative::codes::invalid_request); error.message = std::move(message);
        return Result::failure(std::move(error));
    };
    const auto* list = args.size() == 1 ? std::get_if<std::vector<authoritative::Value>>(&args[0].data) : nullptr;
    if (!list || list->empty()) return refuse("Assemble_Fleet requires a table of units");
    std::optional<sim::galactic::FleetId> assembled;
    sim::galactic::PlanetId at{};
    for (const auto& item : *list) {
        const auto* object = std::get_if<authoritative::Handle>(&item.data);
        if (!object || object->kind != handle_game_object)
            return refuse("Assemble_Fleet -- unexpected type found in table of units to assemble. These should all be game objects");
        const auto into = assembled.value_or(0);
        const auto live = [&](sim::EntityId id) -> const sim::galactic::CensusObject* {
            const auto* row = world.object(id, into);
            return row && !row->dead && !row->delete_pending ? row : nullptr;
        };
        const auto* actor = live(object->id);
        const auto* fleet = world.fleet(object->id, into);
        const bool member = !fleet && actor && actor->container != object->id && world.fleet(actor->container, into);
        if (member) fleet = world.fleet(actor->container, into);
        if (!fleet) {
            if (world.planet(object->id)) continue;
            if (!actor) return refuse("Assemble_Fleet -- dead object found in table of units to assemble.");
            const auto owner = actor->owner;
            const auto from = actor->planet;
            if (assembled && from != at) return refuse("Assemble_Fleet -- failed because not all units are at the same planet");
            // The unit on the surface is the unit or the transport it rides in: the one whose container is the planet.
            sim::EntityId lifted_unit = object->id;
            std::size_t depth = 0;
            for (const auto* row = actor; row && row->container != from; ++depth) {
                lifted_unit = row->container != lifted_unit ? row->container : 0;
                row = lifted_unit ? live(lifted_unit) : nullptr;
                if (!row || depth > sim::galactic::galactic_max_objects) { lifted_unit = 0; break; }
            }
            if (!lifted_unit) return refuse("Assemble_Fleet: the unit is neither in a fleet nor landed on a planet");
            auto lifted = world.lift(owner, lifted_unit, into);
            if (!lifted) return Result::failure(lifted.error());
            if (!lifted.value().admitted || !lifted.value().object)
                return refuse("Assemble_Fleet: the unit could not be lifted into orbit");
            if (!assembled) { assembled = lifted.value().object; at = from; }
            continue;
        }
        if (fleet->motion.transit) {
            if (member) return refuse("Assemble_Fleet -- a unit is in a fleet that is in transit.");
            continue; // a fleet in transit has no planet as its container
        }
        if (!assembled) { assembled = fleet->id; at = fleet->orbit; continue; }
        if (fleet->orbit != at) return refuse("Assemble_Fleet -- failed because not all units are at the same planet");
        if (fleet->id != *assembled) {
            // RGC-177: the fleet merges into the assembled one under the unit's owner; a merge the fleet rules refuse is passed over,
            // as the original ignores its fleet event's result.
            auto merged = world.merge(actor ? actor->owner : fleet->owner, sim::galactic::MergeFleets{fleet->id, *assembled});
            if (!merged) return Result::failure(merged.error());
        }
    }
    return Result::success(assembled);
}
} // namespace eawr::script::foc
