#include "eawr/core/load_profile.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"

#include "../math/bounds.hpp"
#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "entity_lookup.hpp"
#include "blast_internal.hpp"
#include "fighters_internal.hpp"
#include "motion_internal.hpp"
#include "orders_internal.hpp"
#include "staging.hpp"
#include "session_impl.hpp"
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

core::Result<void> detail::prepare_projectile_defences(CombatWorld& world,
    const std::span<const ProjectileDefenceAbilityInput> abilities, const PartitionExecutor& executor,
    const std::span<const EntityId> registration_order) {
    if (abilities.size() != world.units.size()) return core::Result<void>::failure(
        diagnostic(diagnostic_codes::invalid_setup, "projectile defence inputs must match combat units"));
    const auto live = [](const CombatUnit& unit) {
        return unit.profile && (!unit.durability || unit.durability->hull.raw() > 0);
    };
    std::vector<SpaceBody> emitters;
    std::vector<std::optional<SpaceBody>> emitter_inputs(world.units.size());
    std::vector<math::Fixed> radii(world.units.size());
    const auto copied = executor.execute_phase("projectile-jamming-inputs", tick_partition_count,
        [&](const std::size_t partition) {
        const auto range = partition_range(partition, world.units.size());
        for (auto slot = range.begin; slot < range.end; ++slot) {
            const auto& unit = world.units[slot];
            if (!abilities[slot].active_jamming || !live(unit) || unit.in_nebula) continue;
            emitter_inputs[slot] = SpaceBody{slot + 1, unit.owner, unit.position};
            radii[slot] = abilities[slot].jamming_radius.value_or(unit.profile->passive_missile_shield_radius);
        }
    });
    if (!copied) return copied;
    math::Fixed reach{};
    for (std::size_t slot = 0; slot < abilities.size(); ++slot) {
        if (!emitter_inputs[slot]) continue;
        emitters.push_back(*emitter_inputs[slot]);
        reach = std::max(reach, radii[slot]);
    }
    const auto built = SpaceIndex::build(emitters);
    if (!built) return core::Result<void>::failure(built.error());
    const auto& index = built.value();
    std::vector<std::optional<ProjectileDefenceSource>> sources(world.units.size());
    std::vector<std::uint8_t> static_sources(world.units.size());
    std::vector<std::optional<core::Diagnostic>> errors(world.units.size());
    const auto prepared = executor.execute_phase("projectile-defence-recipients", tick_partition_count,
        [&](const std::size_t partition) {
        const auto range = partition_range(partition, world.units.size());
        for (auto slot = range.begin; slot < range.end; ++slot) {
            auto& unit = world.units[slot];
            const auto& ability = abilities[slot];
            // FC-78: this frame's stamp (WHE-32) and an earlier one that has not aged out read the same.
            unit.sensor_stamped = false;
            unit.sensor_jammed = unit.sensor_stamp_held;
            if (!live(unit)) continue;
            // Death clones and deleted objects are absent from the live-unit copy;
            // projectiles have their own storage. Combat data and a locomotor are required.
            if (unit.combat && world.motion && (world.motion->find(unit.type_id)
                || world.motion->squadrons.find_craft(unit.type_id))) {
                for (const auto id : index.range(unit.position, reach, RangeMetric::spatial)) {
                    const auto source_slot = static_cast<std::size_t>(id - 1);
                    const auto& emitter = world.units[source_slot];
                    const auto radius = abilities[source_slot].jamming_radius.value_or(
                        emitter.profile->passive_missile_shield_radius);
                    if (!world.hostile(emitter.owner, unit.owner)
                        && within_range(emitter.position, unit.position, radius, RangeMetric::spatial)) {
                        unit.sensor_stamped = true;
                        unit.sensor_jammed = world.sensor_jam_frames != 0;
                        break;
                    }
                }
            }
            const auto passive = unit.profile->passive_missile_shield_radius;
            static_sources[slot] = (passive.raw() > 0 || ability.shield_radius) ? 1U : 0U;
            if (!ability.active_shield && passive.raw() <= 0 && !ability.jammer_registered
                && !(ability.active_jamming && !ability.jammer_registration_explicit)
                && !(ability.shield_radius && unit.sensor_jammed)) continue;
            auto height = math::add(unit.position.z, unit.profile->ranged_target_z_adjust);
            if (!height) { errors[slot] = height.error(); continue; }
            ProjectileDefenceSource source;
            source.id = unit.id; source.owner = unit.owner; source.position = unit.position;
            source.adjusted_position = {unit.position.x, unit.position.y, height.value()};
            source.active_shield = ability.active_shield;
            source.passive_shield = passive.raw() > 0;
            source.sensor_jammed = unit.sensor_jammed;
            source.passive_radius = passive;
            source.shield_radius = ability.shield_radius;
            source.jamming_radius = ability.jamming_radius;
            sources[slot] = source;
        }
    });
    if (!prepared) return prepared;
    std::vector<ProjectileDefenceSource> registered;
    world.static_projectile_defences.clear();
    for (std::size_t slot = 0; slot < sources.size(); ++slot) {
        if (errors[slot]) return core::Result<void>::failure(*errors[slot]);
        if (static_sources[slot]) world.static_projectile_defences.push_back(world.units[slot].id);
    }
    for (const auto id : registration_order) {
        const auto unit = std::lower_bound(world.units.begin(), world.units.end(), id,
            [](const CombatUnit& candidate, const EntityId value) { return candidate.id < value; });
        if (unit == world.units.end() || unit->id != id) continue;
        auto& source = sources[static_cast<std::size_t>(unit - world.units.begin())];
        if (source) { registered.push_back(*source); source.reset(); }
    }
    for (const auto& source : sources) {
        if (source) registered.push_back(*source);
    }
    return world.projectile_defences.rebuild(std::move(registered));
}

// BP-01: the workers fill one owner mask each and the masks are combined in order.
core::Result<std::uint64_t> TacticalSession::Impl::base_power_players(const std::vector<LiveUnit>& units,
    const PartitionExecutor& executor) const {
    std::array<std::uint64_t, tick_partition_count> bearers{};
    const auto gathered = executor.execute_phase("base-power", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, units.size());
        for (auto slot = range.begin; slot < range.end; ++slot) {
            const auto* health = health_profile(units[slot]);
            if (health == nullptr || !health->provides_base_power
                || (units[slot].durability && units[slot].durability->hull.raw() <= 0)) continue;
            const auto owner = std::lower_bound(setup.players.begin(), setup.players.end(), units[slot].state.owner,
                [](const Player& candidate, const PlayerId id) { return candidate.player_id < id; });
            bearers[partition] |= std::uint64_t{1} << static_cast<std::size_t>(owner - setup.players.begin());
        }
    });
    if (!gathered) return core::Result<std::uint64_t>::failure(gathered.error());
    std::uint64_t owners{};
    for (const auto mask : bearers) owners |= mask;
    std::uint64_t powered{};
    for (std::size_t owner = 0; owner < setup.players.size(); ++owner) {
        if ((owners & (std::uint64_t{1} << owner)) == 0) continue;
        for (std::size_t player = 0; player < setup.players.size(); ++player)
            if (player == owner || allied(setup.players[owner].player_id, setup.players[player].player_id))
                powered |= std::uint64_t{1} << player;
    }
    return core::Result<std::uint64_t>::success(powered);
}

core::Result<detail::CombatWorld> TacticalSession::Impl::combat_world(std::vector<LiveUnit>& units,
    const std::vector<std::pair<EntityId, math::Vec3>>& starts, const std::uint64_t frame,
    const PartitionExecutor& executor, const bool cease_fire, detail::CombatWorld* const replaced) const {
        detail::CombatWorld world;
        world.players = setup.players;
        world.relationships = snapshot_players;
        world.table = &combat;
        world.motion = &motion;
        world.rules = &durability.rules;
        world.damage = durability.damage ? &*durability.damage : nullptr;
        world.seed = setup.seed;
        world.frame = frame;
        world.sensor_jam_frames = abilities.sensor_jam_frames;
        if (land) world.land_terrain = &land->occupancy.terrain();
        if (combat.profiles.empty()) {
            return core::Result<detail::CombatWorld>::success(std::move(world)); // no unit fights
        }
        world.units.resize(units.size());
        std::vector<SpaceBody> bodies(units.size());
        std::vector<std::optional<core::Diagnostic>> errors(units.size());
        std::vector<detail::ProjectileDefenceAbilityInput> defence_inputs(units.size());
        const auto instances = current_snapshot->instances();
        // BP-01: which players have base power. Only content with a type that needs it pays for the gather.
        std::uint64_t powered_players{}; // bit k: players[k]
        if (std::any_of(durability.profiles.begin(), durability.profiles.end(),
                [](const DurabilityProfile& profile) { return profile.requires_base_power; })) {
            const auto powered = base_power_players(units, executor);
            if (!powered) return core::Result<detail::CombatWorld>::failure(powered.error());
            powered_players = powered.value();
        }
        const auto filled = executor.execute_phase("combat-world", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, units.size());
            if (range.begin == range.end) return;
            auto published = std::lower_bound(instances.begin(), instances.end(), units[range.begin].state.entity_id,
                [](const TacticalInstance& instance, const EntityId id) { return instance.entity_id < id; });
            auto start = std::lower_bound(starts.begin(), starts.end(), units[range.begin].state.entity_id,
                [](const std::pair<EntityId, math::Vec3>& item, const EntityId id) { return item.first < id; });
            for (auto slot = range.begin; slot < range.end; ++slot) {
                auto& unit = units[slot];
                const auto& state = unit.state;
                auto& entry = world.units[slot];
                entry.id = state.entity_id;
                entry.type_id = state.type_id;
                entry.owner = state.owner;
                entry.weapons_enabled = !retreat_holds(state.entity_id) && retreat_state.phase < RetreatPhase::escaping;
                if (unit.abilities && unit.abilities->deploy_pose) entry.deploy_pose = unit.abilities->deploy_pose;
                const auto lobby = std::lower_bound(economy.players.begin(), economy.players.end(), state.owner,
                    [](const EconomyPlayer& candidate, const PlayerId id) { return candidate.player < id; });
                entry.ai_owned = lobby != economy.players.end() && lobby->player == state.owner && lobby->ai;
                const auto player = std::lower_bound(setup.players.begin(), setup.players.end(), state.owner,
                    [](const Player& candidate, const PlayerId id) { return candidate.player_id < id; });
                entry.team = player->team_id;
                entry.player_index = static_cast<std::size_t>(player - setup.players.begin());
                entry.position = state.position;
                if (!sensor_jams.empty()) {
                    const auto stamp = sensor_jams.find(state.entity_id);
                    entry.sensor_stamp_held = stamp != sensor_jams.end() && frame - stamp->second < abilities.sensor_jam_frames;
                }
                // W-10: where the unit stood before this frame's movement (a unit new this frame: here).
                while (start != starts.end() && start->first < state.entity_id) ++start;
                entry.previous_position = start != starts.end() && start->first == state.entity_id ? start->second : state.position;
                if (unit.position_history) entry.before_previous_position = unit.position_history->before_previous;
                // WWP-73/74, BK-05: combat reads the same rolled bone placement as the hull.
                auto transform = unit_transform(unit);
                if (!transform) {
                    errors[slot] = detail::diagnostic(diagnostic_codes::worker_failure,
                        "tick " + std::to_string(frame) + " unit " + std::to_string(state.entity_id) + ": "
                            + transform.error().message);
                    continue;
                }
                entry.transform = transform.value();
                while (published != instances.end() && published->entity_id < state.entity_id) {
                    ++published;
                }
                if (published != instances.end() && published->entity_id == state.entity_id) {
                    entry.visible_to = published->visible_to;
                }
                // LC-90: a land session with a fog grid reads the same published mask as space (the land fog service runs
                // each tick), so the shared weapon, aim and target gates see a fogged enemy as not visible. Content
                // that binds no fog grid (a land start always binds one) has no fog to read: everything is visible.
                if (land && !fog) entry.visible_to = ~std::uint64_t{0};
                const bool land_wrapper = land && land->requests.contains(state.entity_id);
                entry.profile = land_wrapper ? nullptr : combat.find_target_type(state.type_id);
                // WLAB-19/71, WDP-09: orders, squad scans and shots all select the active barrel, even on a static model.
                if (land && entry.profile) entry.alternate_projectile = land->alternate_projectile(entry.id);
                if (land && entry.profile && !land->content.fire_deployments.empty()) {
                    const auto fire = land->content.fire_deployments.find(state.type_id);
                    if (fire != land->content.fire_deployments.end()) {
                        entry.deployment = &fire->second;
                        const auto members = land->movement.members();
                        const auto member = std::lower_bound(members.begin(), members.end(), state.entity_id,
                            [](const auto& row, EntityId id) { return row.object < id; });
                        if (member != members.end() && member->object == state.entity_id && member->state >= LandWalkState::deploying) {
                            entry.fire_form = member->state == LandWalkState::deployed && member->gates.deployment_almost_finished
                                && (fire->second.automatic || land->movement.builder_locked(member->squad))
                                ? detail::CombatUnit::FireForm::deployed : detail::CombatUnit::FireForm::changing;
                        }
                    }
                }
                entry.footprint = land_wrapper ? nullptr : combat.footprint(state.type_id);
                entry.deployed_extents = deployed_extents(state.entity_id, entry.footprint);
                entry.durability_profile = land_wrapper ? nullptr : health_profile(unit);
                entry.durability = unit.durability ? &*unit.durability : nullptr;
                entry.combat = unit.combat ? &*unit.combat : nullptr;
                entry.immobile = setup.domain == BattleDomain::space && entry.profile != nullptr && !entry.profile->star_base
                    && !entry.profile->tactical_super_weapon && !motion.space_locomotor(state.type_id)
                    && !motion.squadrons.find_craft(state.type_id);
                entry.ship = setup.domain == BattleDomain::space && entry.profile != nullptr && !entry.immobile
                    && motion.find(state.type_id) != nullptr && !motion.squadrons.find_craft(state.type_id);
                entry.ship_formation = entry.ship
                    && !(unit.combat && unit.combat->formationless && state.order.kind == OrderKind::none);
                // A-04: only a unit at rest turns toward its target.
                entry.can_turn = unit.motion && unit.motion->kind == MotionKind::none && !unit.formation
                    && motion.find(state.type_id) != nullptr;
                // WMV-20: unit-destination facing is independent of the scanned combat target.
                // A position order contributes no destination; moving ships keep their path yaw.
                if (entry.can_turn && state.order.target != invalid_entity_id
                    && (state.order.kind == OrderKind::attack_move || state.order.kind == OrderKind::guard)) {
                    const auto destination = std::lower_bound(units.cbegin(), units.cend(), state.order.target,
                        [](const LiveUnit& candidate, const EntityId id) { return candidate.state.entity_id < id; });
                    const auto sight = std::lower_bound(instances.begin(), instances.end(), state.order.target,
                        [](const TacticalInstance& candidate, const EntityId id) { return candidate.entity_id < id; });
                    if (destination != units.cend() && destination->state.entity_id == state.order.target
                        && sight != instances.end() && sight->entity_id == state.order.target
                        && (sight->visible_to & (std::uint64_t{1} << entry.player_index)) != 0)
                        entry.facing_destination = destination->state.position;
                }
                // OR-12: a ship's attack or attack-move on a unit names its formation's attack target; a squadron's
                // craft read their team's instead (WSQ-41). Without a locomotor there is no formation to restore a
                // lost target, even when the object has a speed and turn rate (T-08).
                if ((state.order.kind == OrderKind::attack || state.order.kind == OrderKind::attack_move)
                    && state.order.target != invalid_entity_id && !entry.immobile
                    && motion.find(state.type_id) != nullptr && !motion.squadrons.find_craft(state.type_id)) {
                    entry.order_target = state.order.target;
                    entry.order_hardpoint = state.order.hardpoint;
                }
                entry.weapon_delay = ability_factor(unit, AbilityModifier::weapon_delay);
                entry.fire_rate = ion_fire_rate(unit.ion_stun, world.frame); // IS-06
                entry.hold_fire = unit.hold_fire || cease_fire;
                // BP-01: an object that needs base power has no target and does not fire while its player has none.
                const bool needs_power = entry.durability_profile != nullptr && entry.durability_profile->requires_base_power;
                entry.unpowered = needs_power
                    && (powered_players & (std::uint64_t{1} << entry.player_index)) == 0;
                if (entry.unpowered) entry.hold_fire = true;
                unit.unpowered = entry.unpowered; // published for the power-down and power-up clips (UA-05)
                entry.opportunity_fire_prevented = unit.script_view && unit.script_view->opportunity_fire_prevented;
                // WTA-21: a Set_Targeting_Priorities index the table does not hold (a hand-edited checkpoint) is ignored.
                if (unit.script_view && unit.script_view->targeting_set && *unit.script_view->targeting_set < combat.priority_sets.size())
                    entry.priority_override = unit.script_view->targeting_set;
                // WFR-01: the fire range and the targeting range grow by the summed category winners.
                if (unit.upgrade_bonuses[6].raw() != 0) {
                    entry.fire_range = math::Fixed::from_raw(math::Fixed::scale + unit.upgrade_bonuses[6].raw());
                    entry.range_bonus = entry.fire_range;
                }
                entry.scatter_radius = ability_factor(unit, AbilityModifier::scatter_radius);
                if (unit.corrupt) entry.corrupt_inaccuracy = unit.corrupt->inaccuracy;
                entry.in_nebula = unit.nebula && unit.nebula->present;
                entry.object_fire_rate = ability_factor(unit, AbilityModifier::fire_rate);
                if (unit.abilities) {
                    const auto& profile = *abilities.find(state.type_id);
                    auto& defence = defence_inputs[slot];
                    if (const auto shield = ability_slot(profile, AbilityKind::missile_shield)) {
                        defence.shield_radius = profile.abilities[*shield].effective_radius;
                        defence.active_shield = unit.abilities->slots[*shield].active;
                    }
                    if (const auto jammer = ability_slot(profile, AbilityKind::sensor_jamming)) {
                        defence.jamming_radius = profile.abilities[*jammer].effective_radius;
                        if (profile.abilities[*jammer].gui_activated_ability_name.empty()) {
                            defence.active_jamming = unit.abilities->slots[*jammer].active;
                        }
                    }
                    for (std::size_t special = 0; special < profile.special.size(); ++special) {
                        if (profile.special[special].kind != SpecialAbilityKind::sensor_jamming) continue;
                        const auto& jammer = unit.abilities->special.slots[special];
                        defence.jammer_registration_explicit = true;
                        defence.active_jamming = defence.active_jamming || jammer.jammer_active;
                        defence.jammer_registered = defence.jammer_registered || jammer.jammer_registered;
                    }
                    // #7940: only the unit-ability list's entries 0 and 1 are modes: each, while on, picks the
                    // hardpoint multiplier and gate, and a WEAPONS_ENABLED flag of false silences the unit.
                    for (std::uint32_t listed = 0; listed < mode_entry_count; ++listed) {
                        const auto mode = mode_slot(profile, listed);
                        if (!mode || !unit.abilities->slots[*mode].active) continue;
                        entry.mode_ability[listed] = profile.abilities[*mode].kind;
                        if (land && profile.abilities[*mode].modifiers.allow_target_diminishing_firepower)
                            entry.allow_target_diminishing_firepower = profile.abilities[*mode].modifiers.allow_target_diminishing_firepower;
                        if (profile.abilities[*mode].modifiers.weapons_enabled == false) entry.weapons_enabled = false;
                    }
                    if (const auto rocket = ability_slot(profile, AbilityKind::rocket_attack))
                        entry.rocket_attack = unit.abilities->slots[*rocket].active;
                    entry.ability_attack_range = ability_attack_distance(profile, *unit.abilities);
                    entry.stealth_on = unit.abilities->stealth_on;
                    if (const auto blast = ability_slot(profile, AbilityKind::blast); blast && unit.abilities->charged_blast) {
                        entry.charged_blast = unit.abilities->charged_blast;
                        entry.blast_damage_multiplier = profile.abilities[*blast].charged_blast->damage_multiplier;
                    }
                    entry.stealth_invisible = stealth_invisible(*unit.abilities, world.frame, &profile);
                    const auto index = ability_slot(profile, AbilityKind::barrage);
                    if (index && unit.abilities->slots[*index].active) {
                        entry.barrage_target = unit.abilities->slots[*index].target;
                        entry.fixed_inaccuracy = profile.abilities[*index].fixed_inaccuracy;
                    }
                }
                bodies[slot] = SpaceBody{state.entity_id, state.owner, state.position};
            }
        });
        if (!filled) return core::Result<detail::CombatWorld>::failure(filled.error());
        for (std::size_t slot = 0; slot < errors.size(); ++slot) {
            if (errors[slot]) return core::Result<detail::CombatWorld>::failure(std::move(*errors[slot]));
        }
        auto defences = detail::prepare_projectile_defences(world, defence_inputs, executor, projectile_defence_order);
        if (!defences) return core::Result<detail::CombatWorld>::failure(defences.error());
        // The index is a function of the bodies, and the team rosters of the same units and of the squadrons, which change only
        // in a tick's commit. With equal bodies the replaced view's are the ones a build would give.
        if (replaced != nullptr && std::equal(bodies.begin(), bodies.end(), replaced->index.bodies().begin(), replaced->index.bodies().end())) {
            world.index = std::move(replaced->index);
            world.teams = std::move(replaced->teams);
            world.unit_team_slots = std::move(replaced->unit_team_slots);
        } else {
            auto index = SpaceIndex::build(bodies);
            if (!index) {
                return core::Result<detail::CombatWorld>::failure(index.error());
            }
            world.index = std::move(index).value();
            // #424: a player's attack on a squadron targets its team container, which its attackers
            // resolve to one of its live craft (FO-04).
            world.rebuild_teams(squadrons, setup.domain);
        }
        // WST-11: suitability tests the held team object before resolving a firing member.
        // Derive its cloak from the same nonempty/all-live-members rule as attack admission.
        std::vector<std::uint8_t> team_stealth(world.teams.size());
        const auto cloaked = executor.execute_phase("combat-team-stealth", tick_partition_count,
            [&](const std::size_t partition) {
            const auto range = partition_range(partition, world.teams.size());
            for (auto slot = range.begin; slot < range.end; ++slot) {
                bool any = false, on = true, hidden = true;
                for (const auto member : world.teams[slot].second) {
                    const auto* craft = world.find(member);
                    if (craft == nullptr) continue;
                    any = true;
                    on = on && craft->stealth_on;
                    hidden = hidden && craft->stealth_invisible;
                }
                team_stealth[slot] = static_cast<std::uint8_t>((any && on ? 1U : 0U) | (any && hidden ? 2U : 0U));
            }
        });
        if (!cloaked) return core::Result<detail::CombatWorld>::failure(cloaked.error());
        for (std::size_t slot = 0; slot < world.teams.size(); ++slot) {
            const auto container = world.teams[slot].first;
            auto* found = detail::find_entity(world.units, container, [](const auto& row) { return row.id; });
            if (found == nullptr) continue;
            found->stealth_on = (team_stealth[slot] & 1U) != 0;
            found->stealth_invisible = (team_stealth[slot] & 2U) != 0;
        }
        // AB-66 (#561): the craft of a squadron whose ION_CANNON_SHOT is on hold every other shot.
        const auto live = [&](const EntityId id) -> const LiveUnit* {
            return detail::find_entity(units, id, [](const LiveUnit& unit) { return unit.state.entity_id; });
        };
        for (const auto& [container, members] : world.teams) {
            const auto* owner = live(container);
            const auto* slot = owner != nullptr ? ion_slot(*owner) : nullptr;
            if (slot == nullptr || !slot->active) continue;
            const auto* target = live(slot->target);
            for (const auto member : members) {
                const auto* craft = live(member);
                if (craft == nullptr) continue;
                // Filled from the same live rows, in slot order.
                auto* entry = &world.units[static_cast<std::size_t>(craft - units.data())];
                const auto* own = ion_slot(*craft);
                entry->ion_held = true;
                entry->ion_armed = own != nullptr && own->active && !(owner->nebula && owner->nebula->present)
                    && !(target != nullptr && target->nebula && target->nebula->present);
                entry->ion_target = slot->target;
                entry->ion_target_hardpoint = slot->target_hardpoint;
            }
        }
        const auto lucky = std::none_of(abilities.profiles.begin(), abilities.profiles.end(), [](const auto& profile) {
            return ability_slot(profile, AbilityKind::lucky_shot).has_value();
        }) ? core::Result<void>::success() : executor.execute_phase("combat-lucky-overrides", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, world.units.size());
            for (auto index = range.begin; index < range.end; ++index) {
                auto& entry = world.units[index];
                const auto* member = &units[index];
                const auto* holder = live(world.container_of(entry.id));
                const auto* lock = holder ? lucky_slot(*holder) : nullptr;
                if (!lock) {
                    holder = member;
                    lock = lucky_slot(*member);
                }
                if (!lock || !lock->active) continue;
                entry.lucky_holder_type = holder->state.type_id;
                entry.lucky_held = entry.ion_held = true;
                const auto* target = live(lock->target);
                entry.ion_armed = lucky_slot(*member) && target && lucky_target_valid(*holder, *target);
                entry.ion_target = lock->target;
                entry.ion_target_hardpoint = lock->target_hardpoint;
            }
        });
        if (!lucky) return core::Result<detail::CombatWorld>::failure(lucky.error());
        return core::Result<detail::CombatWorld>::success(std::move(world));
    }

core::Result<std::optional<detail::CollectionTrees::Member>> TacticalSession::Impl::collection_member(
    LiveUnit& unit, const bool projectile) const {
        using Member = std::optional<detail::CollectionTrees::Member>;
        const auto& state = unit.state;
        const auto* profile = combat.find(state.type_id);
        if (profile == nullptr) return core::Result<Member>::success(std::nullopt);
        detail::CullBox bounds;
        if (profile->collision) {
            auto transform = unit_transform(unit);
            if (!transform) return core::Result<Member>::failure(transform.error());
            auto box = *profile->collision;
            // DG-36b: attached geometry can extend outside the parent model's box.
            // Retain those candidates; the narrow phase still decides mesh eligibility.
            if (projectile && profile->mesh_bounds) {
                const auto& meshes = *profile->mesh_bounds;
                box.min = {std::min(box.min.x, meshes.min.x), std::min(box.min.y, meshes.min.y),
                    std::min(box.min.z, meshes.min.z)};
                box.max = {std::max(box.max.x, meshes.max.x), std::max(box.max.y, meshes.max.y),
                    std::max(box.max.z, meshes.max.z)};
            }
            const auto transformed = math::transform_bounds(transform.value(), box.min, box.max);
            if (!transformed) return core::Result<Member>::failure(transformed.error());
            bounds = detail::CullBox{transformed.value().min, transformed.value().max};
        } else {
            const auto tenth = math::Fixed::scale / 10;
            bounds = detail::CullBox{state.position, {math::Fixed::from_raw(state.position.x.raw() + tenth),
                math::Fixed::from_raw(state.position.y.raw() + tenth), math::Fixed::from_raw(state.position.z.raw() + tenth)}};
        }
        return core::Result<Member>::success(detail::CollectionTrees::Member{state.entity_id, state.owner, bounds});
    }

} // namespace eawr::sim::tactical
