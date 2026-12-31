#include "eawr/core/load_profile.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "entity_lookup.hpp"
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
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>


namespace eawr::sim::tactical {

core::Result<void> session_detail::Tick::prepare_targets() {
    auto& moving = gather_.value().moving.value();
    const auto& starts = gather_.value().starts.value();
    const auto& craft_squadron = craft_prep_.value().craft_squadron.value();
    const auto& arrivals = staging_.value().arrivals.value();
    // FS-45/46, FD-75: publish this frame's jammer state before the projectile
    // defence snapshot. Cross-object service-registration order remains a seam.
    std::vector<std::int8_t> jammer_transitions;
    if (auto serviced = impl_->service_jamming(moving, arrivals, named_ability_locks_, tick, executor, jammer_transitions); !serviced)
        return serviced;
    // Targeting phase (#73): after movement and before this tick's commands, so an attack order
    // acts from the next frame like a move. Workers read one immutable world view (the moved
    // units, their health and the last published visibility) and write each unit's combat state
    // and events to its own slot; the serial commit below appends the events in ascending ID.
    targets_.emplace();
    auto& world = targets_.value().world.emplace([&] {
        core::tick_profile::Scope scope("serial.tactical.prepare_targets.world");
        return impl_->combat_world(moving, starts, tick, executor, cease_fire_);
    }());
    if (!world) {
        return core::Result<void>::failure(world.error());
    }
    for (std::size_t i = 0; i < jammer_transitions.size(); ++i)
        if (jammer_transitions[i] != 0) register_jammer(moving[i].state.entity_id, jammer_transitions[i] > 0);
    // FC-78: a stamp outlives its jammer, its range and a nebula: it counts until it ages out. Only stamps a later frame can
    // still read are kept, so content whose stamps last one frame keeps none. Serial over the few jammed units' ascending IDs.
    if (impl_->abilities.sensor_jam_frames > 1) {
        for (const auto& unit : world.value().units)
            if (unit.sensor_stamped) staging_->sensor_jams.insert_or_assign(unit.id, tick);
        std::erase_if(staging_->sensor_jams,
            [&](const auto& entry) { return tick + 1 - entry.second >= impl_->abilities.sensor_jam_frames; });
    }
    // WSQ-45/47: reuse the immutable membership index prepared for movement when
    // frozen space unit_team_slots is not populated (O(1) unit_team_slots avoids
    // std::map lookups on every live candidate in space battles).
    if (world.value().unit_team_slots.empty()) world.value().craft_containers = &craft_squadron;
    // #530 PU-37: a hidden arriving unit is seen only by its own team. Serial over the arrivals.
    for (const auto& [id, arrival] : arrivals) {
        if (arrival.frame >= arrival_shown_frame(arrival)) continue;
        auto& units = world.value().units;
        const auto found = std::lower_bound(units.begin(), units.end(), id,
            [](const detail::CombatUnit& unit, const EntityId value) { return unit.id < value; });
        if (found != units.end() && found->id == id) {
            found->visible_to = 0;
            found->in_limbo = true;
        }
    }
    // CO-11: workers compute each unit's box into its own slot; the collection trees then take the
    // boxes serially in ascending ID, as FoC's trees take each object's transform update in turn
    // (the tree's order is its history, so this commit is ordered by nature: O(units) with a short
    // tree walk each). The targeting phase only reads the trees.
    std::optional<core::tick_profile::Scope> tree_copy("serial.tactical.prepare_targets.tree_copy");
    auto& collection = targets_.value().collection.emplace(impl_->collection);
    auto& projectile_collection = targets_.value().projectile_collection.emplace(impl_->projectile_collection);
    tree_copy.reset();
    if (!impl_->combat.profiles.empty()) {
        // Each partition collects its own range's members and collidables in ascending ID, with how each differs from
        // the committed trees (CO-11): read-only lookups, so they run here and not in the ordered tree update.
        using Trees = detail::CollectionTrees;
        auto& scratch = impl_->box_scratch;
        auto& parts = scratch.parts;
        for (auto& part : parts) {
            part.members.clear();
            part.collidables.clear();
            part.member_changes.clear();
            part.collidable_changes.clear();
            part.error.reset();
        }
        const auto boxed = executor.execute_phase("collection-boxes", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            auto& part = parts[partition];
            for (auto index = range.begin; index < range.end; ++index) {
                std::optional<core::tick_profile::JobScope> profile_job;
                if (core::tick_profile::active_jobs)
                    profile_job.emplace("job.collection-box", moving[index].state.entity_id, nullptr, moving[index].state.type_id);
                // A-07/WSQ-45: ordinary space team locomotion uses type attack
                // extents/radius. A movement formation does not activate the
                // specialized formation-team geometry reader.
                auto member = impl_->collection_member(moving[index]);
                if (!member) {
                    if (!part.error) part.error = detail::diagnostic(diagnostic_codes::worker_failure,
                        "tick " + std::to_string(tick) + " unit " + std::to_string(moving[index].state.entity_id) + ": "
                            + member.error().message);
                    continue;
                }
                const auto* profile = world.value().units[index].profile;
                std::optional<Trees::Member> projectile_box;
                if (impl_->durability.damage && profile != nullptr && profile->living_projectile_collision && profile->collision) {
                    // DG-36b: the second transform differs only if attached meshes extend the box.
                    const auto& box = *profile->collision;
                    const auto& mesh = profile->mesh_bounds;
                    if (!mesh || (mesh->min.x >= box.min.x && mesh->min.y >= box.min.y && mesh->min.z >= box.min.z
                            && mesh->max.x <= box.max.x && mesh->max.y <= box.max.y && mesh->max.z <= box.max.z)) {
                        projectile_box = member.value();
                    } else {
                        auto expanded = impl_->collection_member(moving[index], true);
                        if (!expanded) {
                            if (!part.error) part.error = detail::diagnostic(diagnostic_codes::worker_failure,
                                "tick " + std::to_string(tick) + " unit " + std::to_string(moving[index].state.entity_id)
                                    + ": " + expanded.error().message);
                            continue;
                        }
                        projectile_box = expanded.value();
                    }
                }
                if (!member.value()) continue;
                part.members.push_back(*member.value());
                part.member_changes.push_back(collection.classify(*member.value()));
                // DG-36b: only projectile candidates enclose attached geometry; the ordinary
                // targeting/blast collection keeps the parent's authored bounds and history.
                if (projectile_box) {
                    part.collidables.push_back(*projectile_box);
                    part.collidable_changes.push_back(projectile_collection.classify(*projectile_box));
                }
            }
        });
        if (!boxed) {
            return core::Result<void>::failure(boxed.error());
        }
        for (auto& part : parts) {
            if (part.error) {
                return core::Result<void>::failure(std::move(*part.error));
            }
        }
        mark("collection_boxes_commit", true);
        core::tick_profile::Scope box_commit("serial.tactical.prepare_targets.box_commit");
        // Contiguous copies of the 64 ascending ranges, in range order, are the ascending member lists. The lists and
        // the parts keep their capacity between ticks (reserve is a no-op once they have grown).
        auto& members = scratch.members;
        auto& collidables = scratch.collidables;
        auto& member_changes = scratch.member_changes;
        auto& collidable_changes = scratch.collidable_changes;
        members.clear();
        collidables.clear();
        member_changes.clear();
        collidable_changes.clear();
        for (const auto& part : parts) {
            members.insert(members.end(), part.members.begin(), part.members.end());
            member_changes.insert(member_changes.end(), part.member_changes.begin(), part.member_changes.end());
            collidables.insert(collidables.end(), part.collidables.begin(), part.collidables.end());
            collidable_changes.insert(collidable_changes.end(), part.collidable_changes.begin(), part.collidable_changes.end());
        }
        collection.update(members, member_changes, tick, &impl_->collection_spare);
        projectile_collection.update(collidables, collidable_changes, tick, &impl_->projectile_collection_spare);
        mark("collection_boxes_commit", false);
        world.value().collection = &collection;
        world.value().projectile_collection = &projectile_collection;
    }
    targets_->combat_events.emplace();
    targets_->aim_offsets.emplace();
    targets_->combat_turns.emplace();
    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::retry_buzz_targets(std::vector<LiveUnit>& moving,
        detail::MapStage<SquadronState>& minds, std::map<EntityId, SquadronFrame>& squadron_frames,
        const std::map<EntityId, ArrivalState>& arrivals) {
    if (std::any_of(moving.begin(), moving.end(), [](const LiveUnit& unit) {
        return unit.abilities && unit.abilities->pending_buzz_position;
    })) {
        // FS-23/FC-51: a retained team special attack is attempted before ordinary targeting,
        // independently of the team's scan deadline. UFS-21: a failed request whose
        // approach ended is dropped without recharge (an inferred project policy).
        struct BuzzDecision { std::size_t index; bool apply; };
        std::array<std::vector<BuzzDecision>, tick_partition_count> buzz_requests;
        const auto retried = executor.execute_phase("buzz-request-targeting", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& source = moving[index];
                // TL-22: nor does a departing one release its droids.
                if (!source.abilities || !source.abilities->pending_buzz_position
                    || arrivals.contains(source.state.entity_id) || impl_->departing(source.state.entity_id)) continue;
                const auto mind = minds.find(source.state.entity_id);
                if (mind == minds.end()) {
                    buzz_requests[partition].push_back({index, false});
                    continue;
                }
                const bool ready = impl_->buzz_request_ready(source, *source.abilities->pending_buzz_position, tick);
                const auto& team = mind->second;
                const auto point = *source.abilities->pending_buzz_position;
                const bool approaching = team.mode == SquadronMode::move && team.formation
                    && !team.formation->complete && team.formation->base_position.x == point.x
                    && team.formation->base_position.y == point.y;
                if (ready || !approaching)
                    buzz_requests[partition].push_back({index, ready});
            }
        });
        if (!retried) return retried;
        auto& next_id = staging_->next_id.value();
        std::vector<LiveUnit> droids;
        std::vector<EntityId> created_defaults;
        // Partition ranges and slots are ascending ID; only successful applications allocate IDs
        // and change shared ownership/registration state (WAB-71/FS-08).
        for (const auto& requests : buzz_requests) for (const auto& decision : requests) {
            auto& source = moving[decision.index];
            if (!decision.apply) {
                source.abilities->pending_buzz_position.reset();
                source.abilities->pending_buzz_controller = {};
                continue;
            }
            if (next_id == invalid_entity_id) continue;
            const auto point = *source.abilities->pending_buzz_position;
            auto made = impl_->create_buzz_droids(source, point, tick, next_id);
            if (!made) return core::Result<void>::failure(made.error());
            auto droid = std::move(made).value();
            if (impl_->motion.squadrons.find_spawner(droid.state.type_id, droid.state.owner) != nullptr)
                staging_->born_spawners.push_back(droid.state.entity_id);
            track_victory_change(nullptr, &droid.state, false);
            const auto* profile = impl_->abilities.find(droid.state.type_id);
            if (profile && std::any_of(profile->abilities.begin(), profile->abilities.end(), [](const auto& ability) {
                    return ability.kind == AbilityKind::replenish_wingmen && ability.active_by_default;
                })) created_defaults.push_back(droid.state.entity_id);
            droids.push_back(std::move(droid));
            apply_squadron_order(minds.at(source.state.entity_id), StopPayload{}, source.state.position, impl_->motion.squadrons);
            auto& frame = squadron_frames.at(source.state.entity_id);
            frame.moving = false;
            frame.scans = true;
            frame.approach = false;
            frame.attacking = false;
        }
        moving.insert(moving.end(), std::make_move_iterator(droids.begin()), std::make_move_iterator(droids.end()));
        if (!created_defaults.empty()) {
            UnitStage staged(std::move(moving));
            const auto first_added = next_id;
            Impl::EconomyStage stage{staging_->ledgers.value(), staging_->arrivals.value(), staging_->shares.value(),
                staging_->crafts.value(), minds, staging_->arrived_squadrons.value(), staging_->born_spawners,
                staging_->earners.value(), next_id, impl_->pad_stage.values, impl_->construction_stage.values,
                staging_->pad_requests.value(), impl_->pad_stage, impl_->construction_stage, pending_economy_cues_,
                &gather_->reinforcement_work.value()};
            const auto applied = impl_->request_creation_defaults(created_defaults, staged, stage, tick);
            if (!applied) return applied;
            for (auto id = first_added; id != invalid_entity_id && id != next_id;
                    id = id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : id + 1) {
                const auto born = staged.find(id);
                if (born != staged.end()) track_victory_change(nullptr, &born->second.state, false);
            }
            moving = staged.release();
        }
    }
    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::refresh_target_inputs(std::vector<LiveUnit>& moving,
        const std::map<EntityId, EntityId>& craft_squadron) {
    // WCC-25: rebuild immutable combat inputs after the existing-projectile commit.
    // Preserve prepared geometry and tree history; only health/ability inputs changed.
    auto refreshed = [&] {
        core::tick_profile::Scope scope("serial.tactical.targets.refresh_world");
        return impl_->combat_world(moving, gather_->starts.value(), tick, executor, cease_fire_, &targets_->world.value().value());
    }();
    if (!refreshed) return core::Result<void>::failure(refreshed.error());
    auto& world = targets_->world.value();
    const auto preserved = executor.execute_phase("combat-input-refresh", tick_partition_count, [&](const std::size_t partition) {
        auto& units = refreshed.value().units;
        const auto range = partition_range(partition, units.size());
        for (auto index = range.begin; index < range.end; ++index) {
            auto& unit = units[index];
            const auto& old = world.value().units;
            if (const auto* previous = index < old.size() && old[index].id == unit.id
                    ? &old[index] : world.value().find(unit.id)) {
                unit.formation_footprint = previous->formation_footprint;
                unit.visible_to = previous->visible_to;
                unit.in_limbo = previous->in_limbo;
                unit.sensor_jammed = unit.sensor_jammed || previous->sensor_jammed; // FC-78: this frame's stamp stands
            }
        }
    });
    if (!preserved) return preserved;
    core::tick_profile::Scope swap_scope("serial.tactical.targets.refresh_swap"); // frees the replaced world
    world = std::move(refreshed);
    if (world.value().unit_team_slots.empty()) world.value().craft_containers = &craft_squadron;
    world.value().collection = &targets_->collection.value();
    world.value().projectile_collection = &targets_->projectile_collection.value();
    return core::Result<void>::success();
}


session_detail::Tick::TeamSearch session_detail::Tick::team_search(const EntityId id, const SquadronFrame& frame,
        const SquadronState& state, const std::vector<LiveUnit>& moving, const detail::CombatWorld& view,
        const std::span<const DurabilityState* const> records) const {
    TeamSearch team;
    team.formation.present = state.formation.has_value();
    team.formation.leader = view.find(frame.leader);
    team.divert = frame.profile->idle_chase_range;
    if (state.diversion == SquadronDiversion::attack_move)
        team.divert = frame.profile->attack_move_response_range;
    else if (state.mode == SquadronMode::escort || state.diversion == SquadronDiversion::guard)
        team.divert = frame.profile->guard_chase_range;
    team.anchor = frame.hold;
    const auto* container = live_unit(moving, id);
    if (state.formation) {
        const auto& held = *state.formation;
        // WSQ-41/FO-03: read the retained base kind, including after a face.
        // Object attack-move uses escort mode in this model, but its diversion
        // kind distinguishes the native attack-on-path destination from guard.
        const bool attack_move_base = state.diversion == SquadronDiversion::attack_move;
        if (state.diversion != SquadronDiversion::guard
            && (state.mode != SquadronMode::escort || attack_move_base)) {
            team.formation.base_attack_target = held.base_target;
            if (!attack_move_base && held.attack_target == held.base_target)
                team.formation.base_attack_hardpoint = held.attack_hardpoint;
        }
        team.anchor = held.base_position;
        if (const auto* destination = view.find(held.base_target)) team.anchor = destination->position;
        const bool escort = state.mode == SquadronMode::escort;
        team.formation.unbounded = !held.complete && state.diversion == SquadronDiversion::attack_move;
        const auto position = container != nullptr ? container->state.position : team.anchor;
        team.formation.allows_divert = team.formation.unbounded || ((held.has_reached_done || escort)
            && (held.base_target == invalid_entity_id || escort)
            && (held.complete || within_range(position, team.anchor, team.divert, RangeMetric::planar)));
        team.formation.attacker_extension = frame.profile->autonomous_move_extension_vs_attacker;
        team.formation.members = records;
        if (escort && !attack_move_base)
            escort_context(team.formation, live_unit(moving, held.base_target));
    }
    // WSQ-41/47: only the team's own attack order shares as the player's: the order's
    // target (or its team container) must be the target the team holds, so an autonomous
    // find after the base target is lost is not taken for it. FT-06: a launched
    // squadron takes no target for its first second, a player's too.
    if (view.frame >= state.next_scan_frame && container != nullptr
        && container->state.order.kind == OrderKind::attack && state.target != invalid_entity_id) {
        const auto order_target = container->state.order.target;
        const auto order_parent = view.container_of(order_target);
        team.player_attack = (order_parent != invalid_entity_id ? order_parent : order_target) == state.target;
    }
    // WCC-25: the team holds any valid-type object, but a member takes it only through the
    // ship-level type admission (a pad without living-projectile contact stays the team's,
    // #3922). This gate is the only defence: a prepared member fires whatever it holds. A
    // target missing from the view is left to the existing dead-target handling.
    if (team.player_attack) {
        const auto* shared = view.find(state.target);
        team.player_attack = shared == nullptr || detail::target_type_admissible(view, *shared);
    }
    team.approach = state.approach;
    team.target = state.target;
    team.target_hardpoint = state.target_hardpoint;
    team.destination = state.formation ? state.formation->attack_target : invalid_entity_id;
    team.enabled = frame.scans && view.frame >= state.next_scan_frame;
    return team;
}


void session_detail::Tick::search_member_target(const detail::CombatWorld& view, const detail::CombatUnit& craft,
        const CombatState& own, MemberSearch& search) {
    const auto& team = search.team;
    search.searched = true;
    // Target scans never read or write CombatState::weapons; only copy the scalar
    // targeting fields when the formation overrides the craft's input.
    CombatState adjusted;
    bool use_adjusted = false;
    if (team.player_attack) {
        detail::TargetScan::from(own).apply_to(adjusted);
        adjusted.attack_target = team.target;
        adjusted.attack_hardpoint = team.target_hardpoint;
        adjusted.direct = true;
        use_adjusted = true;
    } else if (own.direct && team.formation.present && own.attack_target != team.formation.base_attack_target) {
        // FO-03/05: a replacement base must not re-share its predecessor's
        // adopted direct target. Clear in each member's private input even
        // when this order admits no scan. Dead holders retain FS-09's turn.
        const auto* previous = view.find(own.attack_target);
        if (previous != nullptr && (!previous->durability || previous->durability->hull.raw() > 0)) {
            detail::TargetScan::from(own).apply_to(adjusted);
            adjusted.attack_target = invalid_entity_id;
            adjusted.attack_hardpoint = no_hardpoint;
            adjusted.direct = false;
            use_adjusted = true;
        }
    }
    if (!team.enabled) {
        search.scanned = detail::TargetScan::from(use_adjusted ? adjusted : own);
        return;
    }
    core::tick_profile::JobScope search_job("job.squadron-target", craft.id, nullptr, craft.type_id);
    auto unit = craft;
    unit.combat = use_adjusted ? &adjusted : &own;
    unit.squadron_idle = false;
    unit.approaching_ordered_hardpoint = team.player_attack && team.approach;
    search.scanned = detail::target_combat_scan(view, unit, team.divert, team.destination, team.anchor, &team.formation);
}


core::Result<void> session_detail::Tick::prepare_weapon_targets(std::vector<LiveUnit>& moving,
        const std::map<EntityId, ArrivalState>& arrivals, const std::map<EntityId, EntityId>& craft_squadron,
        const std::span<const SquadronSlot> squadron_slots, const std::span<const std::uint32_t> unit_squadron_slot,
        const std::vector<WeaponTargetInput>& weapon_inputs, const std::vector<bool>& weapon_idle,
        std::map<EntityId, std::pair<std::size_t, EntityId>>& acquired, detail::MapStage<SquadronState>& minds,
        const detail::CombatWorld& view, std::vector<std::optional<detail::CombatStep>>& combat_steps,
        std::vector<std::optional<core::Diagnostic>>& combat_errors) {
    struct Pairing {
        std::size_t notification{}, roster_slot{};
        EntityId self{};
        std::vector<EntityId> candidates;
    };
    std::array<std::vector<Pairing>, tick_partition_count> pairings;
    auto& crafts = staging_.value().crafts.value();
    constexpr std::uint32_t no_slot = std::numeric_limits<std::uint32_t>::max();
    const bool has_arrivals = !arrivals.empty();
    const bool has_acquired = !acquired.empty();
    const auto targeted = executor.execute_phase("targeting", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, moving.size());
        for (auto index = range.begin; index < range.end; ++index) {
            core::tick_profile::JobScope owner_job("job.targeting", moving[index].state.entity_id, nullptr, moving[index].state.type_id);
            // #530 PU-39: an arriving unit neither targets nor fires.
            if (!moving[index].combat || (has_arrivals && arrivals.contains(moving[index].state.entity_id))) {
                continue;
            }
            // FT-07: a craft holds fire while its squadron (committed above) has no target.
            auto unit = view.units[index];
            EntityId squadron_id = invalid_entity_id;
            const SquadronState* team_ptr = nullptr;
            if (index < unit_squadron_slot.size() && unit_squadron_slot[index] != no_slot) {
                const auto& slot = squadron_slots[unit_squadron_slot[index]];
                squadron_id = slot.container;
                team_ptr = slot.frame->state;
            } else if (!craft_squadron.empty()) {
                if (const auto squadron = craft_squadron.find(unit.id); squadron != craft_squadron.end()) {
                    squadron_id = squadron->second;
                    team_ptr = &minds.read(squadron_id);
                }
            }
            unit.target_prepared = squadron_id != invalid_entity_id;
            std::optional<CombatState> restored_combat;
            if (squadron_id != invalid_entity_id) {
                if (weapon_inputs[index].present) {
                    const auto& saved = weapon_inputs[index];
                    const auto& current = *moving[index].combat;
                    if (current.attack_target != saved.attack_target || current.attack_hardpoint != saved.attack_hardpoint
                        || current.direct != saved.direct) {
                        auto& patched = restored_combat.emplace(current);
                        patched.attack_target = saved.attack_target;
                        patched.attack_hardpoint = saved.attack_hardpoint;
                        patched.direct = saved.direct;
                        unit.combat = &patched;
                    } else {
                        unit.combat = &current;
                    }
                    unit.squadron_idle = weapon_idle[index];
                }
                const auto& team = *team_ptr;
                unit.approaching_ordered_hardpoint = team.approach && team.target == unit.combat->attack_target
                    && team.target_hardpoint == unit.combat->attack_hardpoint;
                unit.squadron_formation = team.formation.has_value();
                if (team.formation && team.formation->attack_target == unit.combat->attack_target)
                    unit.formation_hardpoint = team.formation->attack_hardpoint;
                if (has_acquired) {
                    const auto notification = acquired.find(squadron_id);
                    const auto self = notification != acquired.end() ? crafts.find(unit.id) : crafts.end();
                    if (notification != acquired.end() && self != crafts.end() && self->second.chase_until <= tick + 1) {
                        const auto& roster = team.roster;
                        Pairing pairing{notification->second.first,
                            static_cast<std::size_t>(std::find(roster.begin(), roster.end(), unit.id) - roster.begin()), unit.id, {}};
                        // WSQ-20: elapsed timers and target roster order; no cell or follow cone.
                        for (const auto member : minds.read(notification->second.second).roster) {
                            const auto candidate = crafts.find(member);
                            const auto* target = view.find(member);
                            if (candidate != crafts.end() && candidate->second.chase_until <= tick + 1
                                && target != nullptr && view.hostile(unit.owner, target->owner)) pairing.candidates.push_back(member);
                        }
                        if (!pairing.candidates.empty()) pairings[partition].push_back(std::move(pairing));
                    }
                }
            }
            auto stepped = detail::step_combat(view, unit);
            if (!stepped) {
                combat_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                    "tick " + std::to_string(tick) + " unit " + std::to_string(moving[index].state.entity_id) + ": "
                        + stepped.error().message);
                continue;
            }
            combat_steps[index] = std::move(stepped).value();
        }
    });
    if (!targeted) {
        return core::Result<void>::failure(targeted.error());
    }
    core::tick_profile::Scope pairing_scope("serial.tactical.targets.pairing");
    std::vector<Pairing> pairing_commit;
    for (auto& part : pairings) for (auto& pairing : part) pairing_commit.push_back(std::move(pairing));
    std::sort(pairing_commit.begin(), pairing_commit.end(), [](const Pairing& left, const Pairing& right) {
        return std::pair{left.notification, left.roster_slot} < std::pair{right.notification, right.roster_slot};
    });
    // Sparse cross-craft writes, not a serial world scan: a prior recipient cannot be taken again.
    for (const auto& pairing : pairing_commit) {
        if (crafts.read(pairing.self).chase_until > tick + 1) continue;
        for (const auto candidate : pairing.candidates) {
            if (crafts.read(candidate).chase_until > tick + 1) continue;
            auto& self = crafts.at(pairing.self);
            auto& chased = crafts.at(candidate);
            self.chase = candidate;
            self.chase_until = tick + 1 + chase_frames;
            chased.chase = invalid_entity_id;
            chased.chase_until = self.chase_until;
            break;
        }
    }
    for (auto& error : combat_errors) {
        if (error) {
            return core::Result<void>::failure(std::move(*error));
        }
    }
    return core::Result<void>::success();
}


core::Result<void> session_detail::Tick::commit_weapon_targets(std::vector<LiveUnit>& moving,
        std::vector<std::optional<detail::CombatStep>>& combat_steps,
        const std::vector<WeaponTargetInput>& weapon_inputs) {
    core::tick_profile::Scope weapon_commit_scope("serial.tactical.targets.weapon_commit");
    auto& combat_events = targets_.value().combat_events.value();
    auto& aim_offsets = targets_.value().aim_offsets.value();
    // A-04 to A-07: the turns toward ordered targets, in ascending unit ID; planned below.
    auto& combat_turns = targets_.value().combat_turns.value();
    for (std::size_t index = 0; index < moving.size(); ++index) {
        std::optional<core::tick_profile::JobScope> profile_job;
        if (core::tick_profile::active_jobs)
            profile_job.emplace("job.target-commit", moving[index].state.entity_id, nullptr, moving[index].state.type_id);
        if (!combat_steps[index]) {
            continue;
        }
        if (combat_steps[index]->face) {
            combat_turns.emplace_back(moving[index].state.entity_id, *combat_steps[index]->face);
        }
        if (weapon_inputs[index].present) {
            // Later shares update retained targeting state, but cannot change the
            // weapon input of an already-serviced prefix (FS-42/FD-69).
            const auto& published = *moving[index].combat;
            auto& result = combat_steps[index]->state;
            const auto& input = weapon_inputs[index];
            if (published.attack_target != input.attack_target || published.attack_hardpoint != input.attack_hardpoint
                || published.direct != input.direct) {
                result.attack_target = published.attack_target;
                result.attack_hardpoint = published.attack_hardpoint;
                result.direct = published.direct;
            }
        }
        moving[index].combat = std::move(combat_steps[index]->state);
        if (moving[index].abilities && moving[index].abilities->charged_blast)
            moving[index].abilities->charged_blast = combat_steps[index]->charged_blast;
        // EN-05: what the object weapon fired is paid from the pool it was checked against.
        if (combat_steps[index]->energy_spent.raw() > 0 && moving[index].durability) {
            auto& pool = moving[index].durability->energy;
            pool = math::Fixed::from_raw(pool.raw() - combat_steps[index]->energy_spent.raw());
        }
        // WAD-40: worker outputs record clocks in canonical shooter/weapon order.
        for (const auto& shot : combat_steps[index]->manual_fired) {
            manual_clocks_.insert_or_assign(shot.player, ManualPlayerClock{tick, shot.cooldown_frames});
        }
        for (const auto& feedback : combat_steps[index]->manual_feedback) {
            manual_feedback_.push_back(Event{tick, EventKind::manual_target_timeout, feedback.player, 0,
                moving[index].state.entity_id, OrderKind::manual_target, RejectReason::none,
                feedback.hardpoint});
        }
        auto& produced = combat_steps[index]->events;
        // AB-67 (#561): a craft that fired its ion shot at the target has fired it.
        for (const auto& event : produced) {
            // WST-05: any shot of a cloaked unit ends its cloak; the STEALTH countdown runs on.
            if (event.kind == CombatEventKind::weapon_fired && moving[index].abilities) impl_->clear_stealth(moving[index]);
            if (event.kind != CombatEventKind::weapon_fired || (event.outcome & fired_ability_shot) == 0U) continue;
            if (auto* slot = impl_->ion_slot(moving[index]); slot && slot->active) {
                slot->active = false;
                slot->ended = {AbilityEndCause::spent, tick};
            }
        }
        combat_events.insert(combat_events.end(), produced.begin(), produced.end());
        const auto& offsets = combat_steps[index]->aim_offsets;
        aim_offsets.insert(aim_offsets.end(), offsets.begin(), offsets.end());
    }

    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::targets() {
    auto& moving = gather_->moving.value();
    auto& minds = craft_prep_->minds.value();
    auto& squadron_frames = craft_prep_->squadron_frames.value();
    const auto& craft_squadron = craft_prep_->craft_squadron.value();
    const auto& arrivals = staging_->arrivals.value();
    // Declared first, so it is destroyed last: emplaced at the end of the body it times the locals' destruction.
    std::optional<core::tick_profile::Scope> teardown;
    {
        core::tick_profile::Scope scope("serial.tactical.targets.buzz");
        if (auto result = retry_buzz_targets(moving, minds, squadron_frames, arrivals); !result) return result;
    }
    // WSQ-47: a team without a target leaves no member holding one, a player's target too: a new order, the end
    // of its combat or of its move sets the team's target to none, and that sets every member's.
    for (const auto& [container, frame] : squadron_frames) {
        static_cast<void>(container);
        if (frame.state->target != invalid_entity_id) continue;
        for (const auto id : frame.live_roster) {
            auto* member = live_unit(moving, id);
            if (member == nullptr || !member->combat) continue;
            member->combat->attack_target = invalid_entity_id;
            member->combat->attack_hardpoint = no_hardpoint;
            member->combat->direct = false;
        }
    }
    if (auto result = refresh_target_inputs(moving, craft_squadron); !result) return result;
    auto& world = targets_->world.value();
    const auto& view = world.value();

    // FS-18..20/FD-69: scans have disjoint member outputs. Sharing and tails
    // commit in ordinary launch service rank (last-created member first).
    // Registration changes/restored rank producers remain UFS-14/36.
    std::optional<core::tick_profile::Scope> members_scope("serial.tactical.targets.members");
    constexpr std::uint32_t no_slot = std::numeric_limits<std::uint32_t>::max();
    auto& scratch = impl_->targets_scratch;
    auto& scans = scratch.scans;
    if (scans.size() < moving.size()) scans.resize(moving.size());
    for (std::size_t i = 0; i < moving.size(); ++i) scans[i].present = false;
    auto& weapon_inputs = scratch.weapon_inputs;
    weapon_inputs.assign(moving.size(), {});
    auto& weapon_idle = scratch.weapon_idle;
    weapon_idle.assign(moving.size(), false);
    std::map<EntityId, std::pair<std::size_t, EntityId>> acquired;
    auto& squadron_slots = scratch.squadron_slots;
    const std::size_t active_slots = squadron_frames.size();
    if (squadron_slots.size() < active_slots) squadron_slots.resize(active_slots);
    auto& slot_states = scratch.slot_states;
    slot_states.clear();
    slot_states.reserve(active_slots);
    auto& unit_squadron_slot = scratch.unit_squadron_slot;
    unit_squadron_slot.assign(moving.size(), no_slot);
    auto& scan_indices = scratch.scan_indices;
    scan_indices.clear();
    scan_indices.reserve(moving.size());
    const bool has_arrivals = !arrivals.empty();
    // WMV-17: a craft's break-off test counts every live member's damage record, as its team's does.
    std::uint32_t next_slot_index = 0;
    for (const auto& [container, frame] : squadron_frames) {
        auto& slot = squadron_slots[next_slot_index];
        slot_states.push_back(&minds.at(container));
        slot.container = container;
        slot.frame = &frame;
        slot.container_unit = live_unit(moving, container);
        slot.container_view = view.find(container);
        slot.arriving = has_arrivals && arrivals.contains(container);
        slot.member_states.clear();
        slot.member_indices.clear();
        slot.team_records.clear();
        slot.member_states.reserve(frame.live_roster.size());
        slot.member_indices.reserve(frame.live_roster.size());
        slot.team_records.reserve(frame.live_roster.size());
        for (const auto id : frame.live_roster) {
            auto* member = live_unit(moving, id);
            if (member != nullptr && member->durability) slot.team_records.push_back(&*member->durability);
            if (member != nullptr && member->combat) {
                slot.member_states.push_back(&*member->combat);
                const auto index = static_cast<std::size_t>(member - moving.data());
                slot.member_indices.push_back(index);
                unit_squadron_slot[index] = next_slot_index;
                scan_indices.push_back(index);
            }
        }
        ++next_slot_index;
    }
    const auto active_slot_span = std::span<const SquadronSlot>(squadron_slots.data(), active_slots);
    const auto find_slot = [&](const EntityId id) -> const SquadronSlot* {
        return detail::find_entity(active_slot_span, id, [](const SquadronSlot& s) { return s.container; });
    };
    const bool slots_cover_minds = active_slots == minds.size();
    members_scope.reset();
    // WSQ-42/43: no squadron or no combat table leaves no member scan or phase (as before the
    // ordered commit), so the phase map of a squadron-free session is unchanged.
    const std::size_t serviced = squadron_frames.empty() || impl_->combat.profiles.empty() ? 0 : moving.size();
    std::optional<core::tick_profile::Scope> commit_loop_scope("serial.tactical.targets.squadron_commit");
    if (serviced != 0) {
        const auto scanned = executor.execute_phase("squadron-targets", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, scan_indices.size());
            // Members arrive in roster order. The team's inputs are immutable
            // until the serial commit below, which still refreshes stale scans.
            std::uint32_t cached_slot = no_slot;
            TeamSearch inputs;
            for (auto pos = range.begin; pos < range.end; ++pos) {
                const auto index = scan_indices[pos];
                const auto slot_index = unit_squadron_slot[index];
                if (slot_index == no_slot) continue;
                const auto& slot = squadron_slots[slot_index];
                if (slot.arriving || slot.frame->profile == nullptr) continue;
                if (cached_slot != slot_index) {
                    inputs = team_search(slot.container, *slot.frame, *slot.frame->state, moving, view, slot.team_records);
                    cached_slot = slot_index;
                }
                scans[index].present = true;
                scans[index].due(inputs, *moving[index].combat);
                search_member_target(view, view.units[index], *moving[index].combat, scans[index]);
            }
        });
        if (!scanned) return core::Result<void>::failure(scanned.error());
    }
    // Only ordered notification/tail commits run here, and the few searches a share made stale; weapon
    // work stays partitioned. A completed prefix never gets a second object turn.
    for (auto index = serviced; index-- > 0;) {
        auto& scan = scans[index];
        if (!scan.present) continue;
        const auto slot_index = unit_squadron_slot[index];
        auto& slot = squadron_slots[slot_index];
        const auto container = slot.container;
        auto& state = *slot_states[slot_index];
        auto& member = *moving[index].combat;
        // A share invalidates only this team's unserviced searches; completed members keep one weapon input. The
        // team's inputs are read here, once per change, and each craft searches with them at its own turn (below):
        // a second change before that turn costs no search whose result nobody reads.
        if (scan.stale(member, state.formation ? state.formation->attack_target : invalid_entity_id)) {
            const auto team = team_search(container, *slot.frame, state, moving, view, slot.team_records);
            for (const auto pending : slot.member_indices)
                if (pending <= index && scans[pending].present) scans[pending].due(team, *moving[pending].combat);
        }
        if (!scan.searched) search_member_target(view, view.units[index], member, scan);
        const auto old_team_target = state.target;
        const auto selected_parent = view.container_of(scan.scanned.attack_target);
        const auto selected = selected_parent != invalid_entity_id ? selected_parent : scan.scanned.attack_target;
        const SquadronSlot* selected_slot = nullptr;
        bool same_cell = false;
        // Only the autonomous tail can release a held target for leaving its cell.
        // Direct orders and a match with the destination bypass that test (WDF-14).
        if (state.cell && selected != invalid_entity_id && !scan.scanned.direct && scan.team.formation.present
            && (!scan.team.enabled || selected != scan.team.destination)) {
            selected_slot = find_slot(selected);
            if (selected_slot != nullptr) {
                same_cell = selected_slot->frame->state->cell && state.cell == selected_slot->frame->state->cell;
            } else if (!slots_cover_minds) {
                const auto other = minds.find(selected);
                same_cell = other != minds.end() && other->second.cell && state.cell == other->second.cell;
            }
        }
        // The input is validated and this member's turn is now. A later share
        // reaches only lower indices, never this scan's weapons.
        auto committed = detail::commit_squadron_target_scan(view, view.units[index], scan.scanned, selected,
            member, slot.member_states, state, slot.container_view != nullptr ? slot.container_view->position : scan.team.anchor,
            scan.team.divert, scan.team.anchor, scan.team.formation, same_cell, scan.team.enabled);
        if (!committed) return core::Result<void>::failure(committed.error());
        if (committed.value().lost)
            end_combat(container, state, craft_view(slot.frame->leader), committed.value().diverted);
        else if (committed.value().shared && old_team_target != invalid_entity_id) {
            // WSQ-64: sharing a live target is not idle reversion. Leave the old
            // combat cell (WSQ-43/49), but keep the held idle destination.
            state.cell.reset();
            state.joined = false;
        }
        // WSQ-20, FA-06: only a team member is notified, and only of a target with a team.
        if (committed.value().notified) {
            if (selected_slot == nullptr) selected_slot = find_slot(selected);
            if (selected_slot != nullptr && !acquired.contains(container)) {
                const bool self_team = slot.frame->profile == nullptr || !slot.frame->profile->teamless();
                const bool target_team = selected_slot->frame->profile == nullptr || !selected_slot->frame->profile->teamless();
                if (self_team && target_team)
                    acquired.emplace(container, std::pair{acquired.size(), selected});
            }
        }
        const auto destination = state.formation ? state.formation->attack_target : invalid_entity_id;
        weapon_inputs[index] = {true, member.attack_target, member.attack_hardpoint, member.direct};
        // FO-03: the flight to a lost target's last seen place keeps its weapons as the FA-07 approach does.
        const bool seeking = slot.container_unit != nullptr && seeks_lost_target(slot.container_unit->state.order, state);
        weapon_idle[index] = !seeking && ((state.mode == SquadronMode::move && state.diversion == SquadronDiversion::idle
                && !(state.formation && state.formation->returning))
            || (destination == invalid_entity_id && member.attack_target == invalid_entity_id));
    }
    commit_loop_scope.reset();
    auto& combat_steps = scratch.combat_steps;
    combat_steps.resize(moving.size());
    for (auto& step : combat_steps) step.reset();
    auto& combat_errors = scratch.combat_errors;
    combat_errors.resize(moving.size());
    for (auto& error : combat_errors) error.reset();
    if (auto result = prepare_weapon_targets(moving, arrivals, craft_squadron, active_slot_span, unit_squadron_slot, weapon_inputs, weapon_idle, acquired, minds, view, combat_steps, combat_errors); !result) return result;
    if (auto result = commit_weapon_targets(moving, combat_steps, weapon_inputs); !result) return result;
    for (auto& step : combat_steps) step.reset();
    for (auto& error : combat_errors) error.reset();
    teardown.emplace("serial.tactical.targets.teardown");
    return core::Result<void>::success();
}

void session_detail::Tick::release_squadron_target(const EntityId container, SquadronState& state, const EntityId target) {
    state.target = invalid_entity_id;
    state.target_hardpoint = attack_hull;
    state.approach = false;
    hand_target(container, target, invalid_entity_id);
}

void session_detail::Tick::service_squadron_sight(LiveUnit& unit, SquadronState& state, const detail::CombatUnit& target, const bool seen) {
    const auto container = unit.state.entity_id;
    const auto& frames = craft_prep_->squadron_frames.value();
    const auto frame = frames.find(container);
    const auto* leader = frame != frames.end() ? craft_view(frame->second.leader) : nullptr;
    if (!unit.sighting || unit.sighting->target != target.id) unit.sighting = Sighting{target.id, target.position, {}};
    else if (seen) unit.sighting->point = target.position;
    if (leader == nullptr || !state.formation || state.formation->base_target != target.id) return;
    const auto& squadrons = impl_->motion.squadrons;
    if (seen) {
        // WSQ-44: the craft would let go of a target in limbo or under a cloak again at once.
        if ((state.target == invalid_entity_id || state.mode == SquadronMode::move) && !target.in_limbo && !target.stealth_invisible)
            apply_squadron_order(state, AttackPayload{target.id, unit.state.order.hardpoint}, unit.state.position, squadrons);
        return;
    }
    if (state.mode != SquadronMode::idle) return;
    if (state.target != invalid_entity_id) {
        // FT-01: an accepted approach path is flown to its end. An approach without one flies to the place, and its
        // craft keep the ordered target until that flight ends.
        if (state.approach && state.attack_path && !state.attack_path->stack.empty()) return;
        if (state.approach && state.formation->attack_target == target.id) divert_target(container, invalid_entity_id);
        else release_squadron_target(container, state, target.id);
    }
    // FM-26: the container stands on its idle cell's point from the frame after the claim. A lone craft is its own
    // container and never stands there, so its cell's point is tested itself.
    const bool lone = frame->second.live_roster.size() == 1 && frame->second.live_roster.front() == container;
    const auto same_place = [](const math::Vec3& a, const math::Vec3& b) { return a.x == b.x && a.y == b.y; };
    if (!lone && state.idle_cell && !same_place(unit.state.position, state.anchor)) return;
    const auto at = lone && state.idle_cell ? state.anchor : unit.state.position;
    state.idle_cell.reset();
    if (detail::lost_target_reached(at, unit.sighting->point)) {
        release_squadron_target(container, state, target.id);
        unit.state.order = order_for(MovePayload{at}, tick);
        unit.sighting.reset();
        end_combat(container, state, leader, false);
        state.formation = SquadronFormationState{state.anchor, invalid_entity_id, true, true, false};
        return;
    }
    state.cell.reset();
    state.joined = false;
    state.attack_path.reset();
    state.mode = SquadronMode::move;
    state.move_origin = {at.x, at.y, leader->profile->layer_z};
    state.anchor = {unit.sighting->point.x, unit.sighting->point.y, leader->profile->layer_z};
}

core::Result<void> session_detail::Tick::orders() {
    auto& moving = gather_.value().moving.value();
    auto& minds = craft_prep_->minds.value();
    const auto& world = targets_.value().world.value();
    const auto& view = world.value();
    // Orders phase (#452, docs/behaviour/space-orders.md OR-06): every reevaluation interval after
    // its order, a unit approaching another (attack, attack-move or guard on a unit) checks whether
    // it keeps its movement. Workers read the moved units with this tick's targets and write each
    // unit's new approach to its own slot; the paths plan serially in ascending ID after the
    // attack turns, like every plan with avoidance (AV-15).
    std::vector<std::optional<Impl::ApproachPlan>> approach_plans(moving.size());
    bool approaches_due = false;
    for (const auto& unit : moving) {
        approaches_due = approaches_due || impl_->approach_due(unit, tick);
    }
    // WMV-13: the unit's owner sees the target: its own team, else in sight and not hidden by a
    // cloak the unit cannot target (WST-09, T-01's test).
    const auto sees = [](const detail::CombatUnit& unit, const detail::CombatUnit& target) {
        if (target.team == unit.team) return true;
        if (target.stealth_invisible && !(unit.profile != nullptr && unit.profile->target_stealth)) return false;
        return (target.visible_to & (std::uint64_t{1} << unit.player_index)) != 0U;
    };
    if (approaches_due) {
        std::vector<std::optional<core::Diagnostic>> approach_errors(moving.size());
        const auto approached = executor.execute_phase("orders", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& unit = moving[index];
                if (!impl_->approach_due(unit, tick)) continue;
                const auto target_id = Impl::approach_target(unit);
                const auto* target = live_unit(moving, target_id);
                if (target == nullptr) continue;
                // A target the unit's owner does not see is not followed (research E452-11); the
                // unit goes to where it last saw it instead (WMV-13, below).
                const auto* target_view = view.find(target_id);
                const auto* unit_view = view.find(unit.state.entity_id);
                if (target_view != nullptr && unit_view != nullptr && !sees(*unit_view, *target_view)) {
                    continue;
                }
                // OR-08: an attack's approach ends once its target is dead or no longer an enemy.
                if (unit.state.order.kind == OrderKind::attack && target_view != nullptr && unit_view != nullptr
                    && (!view.hostile(unit_view->owner, target_view->owner)
                        || (target_view->durability != nullptr && target_view->durability->hull.raw() <= 0))) {
                    continue;
                }
                auto checked = impl_->approach_check(unit, *target, target_view, tick + 1);
                if (!checked) {
                    approach_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure, "tick "
                        + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id) + ": "
                        + checked.error().message);
                    continue;
                }
                approach_plans[index] = checked.value();
            }
        });
        if (!approached) {
            return core::Result<void>::failure(approached.error());
        }
        for (auto& error : approach_errors) {
            if (error) {
                return core::Result<void>::failure(std::move(*error));
            }
        }
    }
    // WMV-10, WMV-13 (#719): serial, every frame. A unit whose order names a unit keeps where its
    // owner last saw that unit. Once the owner no longer sees it, the order's point is the unit's
    // own place from that last observed position. A unit whose movement has ended (no plan left, no
    // group wait, no search running) less than 40 units from it in the plane becomes a move to where it
    // stands and drops the target; otherwise it plans a move there at the order's checks (OR-06).
    for (std::size_t index = 0; index < moving.size(); ++index) {
        auto& unit = moving[index];
        // OR-29: a detour ends once the unit's movement there has (no plan left, no group wait, no search running); the
        // order's approach resumes at its next check (OR-06), as the original resumes its order under a finished diversion.
        if (unit.state.order.detour && !unit.formation && !impl_->searches.contains(unit.state.entity_id)
            && (!unit.motion || unit.motion->kind == MotionKind::none)) unit.state.order.detour.reset();
        const auto team = minds.find(unit.state.entity_id);
        const bool squadron = team != minds.end() && unit.state.order.kind == OrderKind::attack;
        const auto target_id = squadron ? unit.state.order.target : Impl::order_unit(unit);
        const auto* target = live_unit(moving, target_id);
        const auto* target_view = target != nullptr ? view.find(target_id) : nullptr;
        const auto* unit_view = target_view != nullptr ? view.find(unit.state.entity_id) : nullptr;
        if (unit_view == nullptr) {
            unit.sighting.reset(); // no order on a unit, or the unit is gone (OR-08)
            continue;
        }
        if (squadron) {
            service_squadron_sight(unit, minds.at(team->first), *target_view, sees(*unit_view, *target_view));
            continue;
        }
        if (sees(*unit_view, *target_view)) {
            if (unit.sighting && unit.sighting->target == target_id) unit.sighting->point = target->state.position;
            else unit.sighting = Sighting{target_id, target->state.position, {}};
            continue;
        }
        if (!unit.sighting || unit.sighting->target != target_id) continue;
        if (unit.formation || impl_->searches.contains(unit.state.entity_id)
            || (unit.motion && unit.motion->kind != MotionKind::none)) continue;
        const auto place = detail::offset_place(unit.sighting->point, unit.sighting->offset);
        if (!place) return core::Result<void>::failure(place.error());
        if (!detail::lost_target_reached(unit.state.position, place.value())) {
            const auto issued = unit.state.order.issued_tick;
            if (tick > issued && (tick - issued) % impl_->motion.rules.reevaluation_frames == 0)
                approach_plans[index] = Impl::ApproachPlan{place.value(), tick + 1, {}, {}};
            continue;
        }
        unit.state.order = order_for(MovePayload{unit.state.position}, tick);
        unit.approach.reset();
        unit.sighting.reset();
        if (unit.combat && unit.combat->attack_target == target_id) {
            unit.combat->attack_target = invalid_entity_id;
            unit.combat->attack_hardpoint = no_hardpoint;
            unit.combat->direct = false;
        }
    }
    orders_.emplace();
    // HCB-59 (FS-37/FC-66): after locomotion and targeting,
    // completion reads the moved snapshot; each worker writes one ready slot.
    // Planning remains in the existing ordered commit, never in this worker phase.
    // Component commit derives this gate during its existing loop: empty coordinator identities cost no readiness phase.
    if (impl_->waypoint_queues_present) {
        std::vector<std::uint8_t> ready(moving.size());
        const auto checked = executor.execute_phase("waypoint-completion", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& unit = moving[index];
                if (!unit.waypoints || unit.waypoints->points.empty() || unit.formation) continue;
                if (const auto mind = minds.find(unit.state.entity_id); mind != minds.end()) {
                    ready[index] = mind->second.mode != SquadronMode::move && mind->second.mode != SquadronMode::escort
                        && (mind->second.mode == SquadronMode::idle
                            || (mind->second.formation && mind->second.formation->complete)) ? 1U : 0U;
                } else {
                    ready[index] = unit.motion && unit.motion->kind == MotionKind::none ? 1U : 0U;
                }
            }
        });
        if (!checked) return core::Result<void>::failure(checked.error());
        // DEV-66. A queued fleet leg enters the mapper once, with all survivors.
        std::set<CommandKey> waiting;
        if (impl_->movement_rules.keep_formation || impl_->movement_rules.arrive_together) {
            for (std::size_t index = 0; index < moving.size(); ++index) {
                const auto& route = moving[index].waypoints;
                if (route && route->fleet && !route->points.empty() && !ready[index]) waiting.insert(*route->fleet);
            }
        }
        // HCB-59: each ship formation or squadron team advances independently.
        // FM-02, FC-66/67, FSC-67: a fast formation never waits for another.
        for (std::size_t index = 0; index < moving.size(); ++index) {
            const auto& route = moving[index].waypoints;
            if (route && route->fleet && waiting.contains(*route->fleet)) continue;
            if (ready[index] != 0U) orders_->waypoint_ready.push_back(moving[index].state.entity_id);
        }
    }
    auto& approaches = orders_.value().approaches.emplace();
    for (std::size_t index = 0; index < moving.size(); ++index) {
        if (approach_plans[index]) approaches.emplace_back(moving[index].state.entity_id, *approach_plans[index]);
    }

    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical
