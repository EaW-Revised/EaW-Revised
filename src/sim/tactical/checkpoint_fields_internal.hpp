#pragma once

#include "checkpoint_access_internal.hpp"

// WLK-04: child domains append the spent-lock flag; optional range/invulnerability bits remain.
// WSPL-08: domains 29..32 (21..28 are refused) append the super laser use state to each special-ability slot.
// MV-40: domains 33..36 (the same four, plus 4) append the final facing to each order and queued waypoint leg.
namespace eawr::sim::tactical::checkpoint_detail {

template <> struct Fields<AbilitySlot> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.active, v.autofire, v.started_tick, v.expires_tick, v.ready_tick, v.target, v.target_hardpoint, v.position, v.lucky_autofire_set, v.lucky_spent);
    }
};

template <> struct Fields<AbilitySpawnState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.id, v.type, v.kind, v.owner, v.source, v.position, v.rotation, v.due, v.detonated, v.recipients);
    }
};

template <> struct Fields<AbilityState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.slots, v.replan_due, v.special, v.concentrate_recruits, v.stealth_on, v.stealth_detected, v.stealth_end, v.self_destruct_script, v.pending_buzz_position, v.charged_blast, v.mc30_script);
        if (a.deploy_poses) a(v.deploy_pose);
    }
};

template <> struct Fields<session_detail::Approach> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.prediction_frame);
    }
};

template <> struct Fields<session_detail::PositionHistory> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.previous, v.before_previous);
    }
};

template <> struct Fields<session_detail::Sighting> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.point, v.offset);
    }
};

template <> struct Fields<ArrivalState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.frame, v.exit, v.direction, v.scripted);
        if (a.arrival_holds) a(v.hold);
    }
};

template <> struct Fields<BattleEconomyCue> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.owner, v.type, v.tick, v.kind, v.position, v.visible_to);
    }
};

template <> struct Fields<BattleLoss> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.owner, v.type, v.killer, v.count, v.tick);
    }
};

template <> struct Fields<BattleOutcome> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.condition, v.winner, v.winner_team, v.decided_tick, v.deciding_unit, v.end_tick);
    }
};

template <> struct Fields<BattleProduction> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.owner, v.type, v.tick);
    }
};

template <> struct Fields<CombatModProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.enabled, v.stat, v.value, v.duration_frames, v.categories, v.key);
    }
};

template <> struct Fields<BlastProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.damage, v.radius, v.dropoff, v.tiers, v.max_victims, v.immune_faction, v.max_delay);
    }
};

template <> struct Fields<detail::BlastRecipient> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.id, v.amount, v.delay, v.hardpoint);
    }
};

template <> struct Fields<BuzzDroidState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.droid, v.source_type, v.start, v.active_from);
    }
};

template <> struct Fields<CarriedObject> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.entity_id, v.type_id, v.parent, v.named_hero, v.generic_hero, v.limbo, v.model_visible, v.collidable, v.selected, v.movement_coordinated, v.combat_preserved);
        if (a.held_positions) a(v.held_at);
        a(v.members);
    }
};

template <> struct Fields<CombatCell> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.x, v.y);
    }
};

template <> struct Fields<CombatState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.attack_target, v.direct, v.attack_hardpoint, v.next_scan_frame, v.weapons);
        if (a.fire_handoffs) a(v.handed_target, v.handed_hardpoint, v.formationless);
        if (a.ordered_handoffs) a(v.ordered_split, v.ordered_target, v.ordered_hardpoint);
    }
};

template <> struct Fields<Access::CommandSource> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.id, v.host, v.profile, v.targets);
    }
};

template <> struct Fields<Access::LastingModifier> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.source, v.profile, v.owner);
    }
};

template <> struct Fields<CompletedBuild> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type, v.station, v.object, v.income_modifiers, v.level_up_service_frame, v.script_identity, v.script_position);
    }
};

template <> struct Fields<Access::ConcentrateEffect> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.source, v.category, v.defense, v.speed, v.kind, v.cause, v.modifier, v.stat, v.amount, v.expires);
    }
};

template <> struct Fields<ConstructionState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.parent, v.builder, v.finish_frame, v.increment, v.start_frame);
    }
};

template <> struct Fields<ScriptCreateObjectPayload> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.type, v.owner, v.position, v.identity, v.reinforcement); }
};

template <> struct Fields<DepartureState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.frames_left, v.keep_link); }
};

template <> struct Fields<session_detail::PendingCreation> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.issuer, v.sequence, v.payload, v.attempt, v.ai_excluded); }
};

template <> struct Fields<ScriptViewState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.hidden, v.unselectable, v.ai_excluded, v.identity, v.cannot_be_killed, v.max_speed_override, v.capture_disable_count, v.targeting_set, v.opportunity_fire_prevented);
        if (a.reveal_switches) a(v.reveal_disable_count); }
};

template <> struct Fields<CorruptSystemsState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.source_type, v.started_tick, v.expires_tick, v.drain_per_frame, v.inaccuracy);
    }
};

template <> struct Fields<CraftState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.roll, v.pitch, v.yaw, v.velocity, v.flipping, v.chase, v.chase_until, v.relaxation);
    }
};

template <> struct Fields<DeathSpin> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.unit, v.type, v.owner, v.position, v.roll, v.pitch, v.yaw, v.velocity, v.spin_roll, v.path, v.points, v.lengths, v.travelled);
    }
};

template <> struct Fields<DurabilityProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type_id, v.max_hull, v.max_speed, v.destroyed_with_hardpoints, v.hardpoints, v.max_shields, v.shield_refresh, v.armor_type, v.shield_armor_type, v.allow_diminishing_firepower, v.powered, v.max_energy, v.energy_refresh, v.ion_stun_effect, v.damage_tracking, v.scenario_invulnerable,
            v.requires_base_power, v.provides_base_power);
    }
};

template <> struct Fields<AttackerDamage> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.attacker, v.amount);
    }
};

template <> struct Fields<DurabilityState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.hull, v.hardpoints, v.shields, v.depleted_frame, v.last_hit_frame, v.energy, v.next_shield_frame, v.next_energy_frame, v.disabled, v.repairing_players, v.engines_disabled_until, v.ion_storm_contact, v.window_damage, v.damage_rate, v.attackers);
    }
};

template <> struct Fields<FlightProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.kind, v.target_radius, v.lifetime, v.authored_distance, v.curve_distance, v.curve_offset, v.straight_distance);
    }
};

template <> struct Fields<FlightState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.profile, v.origin, v.aim, v.age_frames, v.path_distance, v.path_initialized, v.shield_redirected, v.shield_allowance, v.path);
    }
};

template <> struct Fields<SpaceMovementRules> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.route_box, v.parking_room, v.parking_hull_factor, v.parking_turning_factor, v.keep_formation,
            v.no_group_dodging, v.formation_turns, v.arrive_together, v.slow_only_while_turning,
            v.minimum_turning_speed, v.scatter_factor);
        if (a.parking_sides) a(v.sides);
    }
};

template <> struct Fields<Footprint> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type_id, v.layer, v.x_extent, v.y_extent, v.radius, v.obstacle, v.asteroid_field, v.ion_storm, v.nebula, v.impassable_asteroid, v.obstacle_offset, v.asteroid_damage, v.locomotor);
        if (a.space_fleet_grouping) {
            a(v.hull_sweep, v.parking_room);
            if (a.parking_sides) a(v.hull_side, v.parking_side, v.parking_yaw);
        }
    }
};

template <> struct Fields<session_detail::FormationWait> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.frame, v.destination, v.max_speed, v.order, v.rank, v.sliced, v.failure_frame);
    }
};

template <> struct Fields<FreeGarrisonSetup> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.player, v.delay_frames, v.templates, v.registered);
    }
};

template <> struct Fields<Access::FreeGarrisonState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.setup, v.registered, v.due_frame, v.pending);
    }
};

template <> struct Fields<HardpointProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.role, v.destroyable, v.max_health, v.repair_amount_per_frame, v.repair_cost_per_frame, v.allows_special_weapon_use, v.special_ability_name);
    }
};

template <> struct Fields<IncomeModifierState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.initialized, v.next_scan_frame, v.attached);
    }
};

template <> struct Fields<IonStunShot> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.frames, v.speed_reduction, v.rate_reduction, v.stack, v.radius);
    }
};

template <> struct Fields<IonStunState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.end_frame, v.speed_reduction, v.rate_reduction);
    }
};

template <> struct Fields<session_detail::LiveUnit> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.state, v.durability, v.motion, v.speed, v.roll, v.combat, v.formation, v.abilities, v.approach, v.ion_stun, v.arrival_vulnerable_until);
        for (std::size_t slot = 0; slot < 6; ++slot) a(v.upgrade_bonuses[slot]);
        if (a.fire_range_bonuses) a(v.upgrade_bonuses[6]);
        a(v.upgraded_durability, v.asteroid_contact, v.nebula, v.corrupt, v.waypoints, v.garrison_unit, v.sighting, v.position_history);
        if (a.script_invulnerable) a(v.script_invulnerable);
        if (a.hold_fire) a(v.hold_fire);
        if (a.suspended_locomotor) a(v.suspended_locomotor);
        if (a.script_view) a(v.script_view);
    }
};

template <> struct Fields<ManualPlayerClock> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.last_fired_frame, v.cooldown_frames);
    }
};

template <> struct Fields<ManualWeaponState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.requesting_player, v.assigned_frame, v.yaw, v.pitch, v.desired_yaw, v.desired_pitch);
    }
};

template <> struct Fields<math::Mat3x4> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.rows);
    }
};

template <> struct Fields<MotionProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type_id, v.max_speed, v.acceleration, v.deceleration, v.rate_of_turn, v.turn_in_place_slowdown, v.roll_rate, v.bank_angle);
        if (a.space_fleet_grouping) a(v.turning_floor);
    }
};

template <> struct Fields<MotionState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.kind, v.start_tick, v.start_position, v.start_yaw, v.start_speed, v.target, v.nodes);
    }
};

template <> struct Fields<session_detail::NebulaContact> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.frame, v.present);
    }
};

template <> struct Fields<OpportunityState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.last_scan_frame);
    }
};

template <> struct Fields<Order> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.kind, v.issued_tick, v.destination, v.target, v.hardpoint, v.through_hazards);
        if (a.final_facing) a(v.final_yaw);
        if (a.attack_detours) a(v.detour);
    }
};

template <> struct Fields<PadState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.progress, v.under_construction, v.constructed, v.cooldown_until, v.cooldown_start, v.contents_locked);
    }
};

template <> struct Fields<Access::PathInputs> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.position, v.yaw, v.speed, v.limits);
    }
};

template <> struct Fields<PathNode> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.frame, v.position, v.yaw, v.speed);
    }
};

template <> struct Fields<Access::PendingBlastDamage> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.due, v.owner, v.damage_type, v.internal_damage_misc, v.recipient, v.amount, v.contacted_mesh);
    }
};

template <> struct Fields<session_detail::PlacementCache> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.position, v.rotation, v.matrix);
    }
};

template <> struct Fields<PlayerEconomy> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.player, v.credits, v.queues, v.pool, v.completed, v.income_residuals, v.pool_version, v.pool_additions, v.pool_addition_frame, v.lifetime, v.tech_level, v.pool_tokens, v.next_pool_token, v.next_queue_entry_id, v.campaign_extra_releases, v.collected_bounty);
    }
};

template <> struct Fields<PlayerQuit> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.player, v.tick);
    }
};

template <> struct Fields<session_detail::PopulationShare> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.owner, v.share);
    }
};

template <> struct Fields<Projectile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.id, v.shooter, v.owner, v.weapon, v.target, v.target_hardpoint, v.position, v.step, v.speed, v.travelled, v.max_travel, v.damage, v.damage_type, v.shield_damage, v.hitpoint_damage, v.allow_diminishing_firepower, v.internal_damage_misc, v.homing, v.locked, v.turn_rate, v.yaw, v.pitch, v.offset, v.energy_damage, v.ion_stun, v.blast, v.explosion_requested, v.source_damage_factor, v.disable_engines_frames, v.flight, v.muzzle_delay_until, v.damage_delay, v.profile_key, v.reflected);
        if (a.random_hardpoints) a(v.damages_random_hardpoints);
        if (a.combat_mods) a(v.combat_mod);
        if (a.accelerating_projectiles) a(v.acceleration);
    }
};

template <> struct Fields<ProjectileProfileKey> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type, v.weapon, v.kind, v.holder);
    }
};

template <> struct Fields<math::Quat> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.x, v.y, v.z, v.w);
    }
};

template <> struct Fields<QueueEntry> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type, v.station, v.paid, v.frames, v.complete_frame, v.entry_id);
    }
};

template <> struct Fields<TacticalSession::ReinforcementSearch> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.token, v.attempt);
    }
};

template <> struct Fields<TacticalSession::ReinforcementSearchResult> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.next_attempt, v.candidates, v.predictions, v.position, v.valid);
    }
};

template <> struct Fields<session_detail::RespawnBatch> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.objects);
    }
};

template <> struct Fields<RespawnState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type, v.owner, v.position, v.rotation);
    }
};

template <> struct Fields<RocketSegment> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.a, v.b, v.c, v.d, v.length);
    }
};

template <> struct Fields<SelfDestructScript> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.last_service, v.nearby, v.threat, v.armed);
    }
};

template <> struct Fields<SpawnEntryState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.alive, v.remaining);
    }
};

template <> struct Fields<SpawnedShip> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.id, v.entry);
    }
};

template <> struct Fields<SpawnerState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.next_service_frame, v.next_spawn_frame, v.ready, v.entries, v.ships, v.selected_tech, v.ready_to_deploy);
    }
};

template <> struct Fields<SpecialAbilitySlot> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.enabled, v.cancelled, v.despawn_success, v.jammer_initialized, v.jammer_active, v.jammer_registered, v.jammer_unregistered,
            v.jammer_remaining, v.jammer_disabled_registration, v.next_service_frame, v.context, v.targets,
            v.laser_face, v.laser_anim_started, v.laser_fired, v.laser_ending, v.laser_face_target,
            v.laser_fire_start, v.laser_anim_tick, v.laser_end_tick);
    }
};

template <> struct Fields<SpecialAbilityState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.service_cancelled, v.slots);
    }
};

template <> struct Fields<SpecialActivationContext> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.owner, v.target, v.mode, v.owner_exists, v.type_exists, v.death_clone, v.map_editor);
    }
};

template <> struct Fields<TswState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.phase, v.serviced, v.target, v.speed, v.countdown, v.speech_mask);
    }
};
template <> struct Fields<TswDeferredVictory> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.kind, v.owner, v.unit); }
};
template <> struct Fields<TswWorld> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.victory_hold, v.planet_destroyed, v.destroyed_targets, v.deferred); }
};
template <> struct Fields<StoryWorld> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.victory_waits, v.deferred, v.retreat_blocked, v.teams, v.reinforcement_blocked, v.fog_off); }
};
template <> struct Fields<StoryTeam> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.player, v.team); }
};
template <> struct Fields<SpecialWeaponState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.recharge_started, v.recharge_until, v.next_pulse_frame, v.target, v.pulses_left, v.instances);
    }
};

template <> struct Fields<Squadron> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.container, v.members, v.company);
    }
};

template <> struct Fields<SquadronReturnWait> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.until, v.point);
    }
};

template <> struct Fields<SquadronFlight> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.since, v.founder, v.place);
    }
};

template <> struct Fields<SquadronFormationState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.base_position, v.base_target, v.complete, v.has_reached_done, v.attack_override, v.attack_target, v.attack_hardpoint, v.route_point, v.returning, v.wait, v.flight);
    }
};

template <> struct Fields<SquadronLane> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.formation, v.origin, v.direction, v.ahead, v.aside);
    }
};

template <> struct Fields<SquadronGroupOrder> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.attack, v.destination, v.target, v.hardpoint);
    }
};

template <> struct Fields<SquadronState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.container, v.squadron_type, v.spawner, v.entry, v.roster, v.mode, v.escorted, v.anchor, v.target, v.target_hardpoint, v.next_scan_frame, v.move_origin, v.approach, v.diversion, v.cell, v.joined, v.idle_cell, v.lane, v.formation, v.garrison_unit, v.attack_path);
        if (a.squadron_group_orders) a(v.group_order);
    }
};

template <> struct Fields<SquadronPathTracker> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.segment, v.started, v.turn_scale, v.speed_scale);
    }
};

template <> struct Fields<SquadronAttackRoute> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.identity, v.nodes, v.trackers, v.aside, v.start_facing, v.ahead, v.node_speeds);
    }
};

template <> struct Fields<SquadronAttackPath> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.cached_position, v.next_refresh_frame, v.collision_identity, v.stack_changed_frame,
            v.escorted_destination, v.initialization_pending, v.failure_frame, v.stack);
    }
};

template <> struct Fields<StarbaseEntry> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.unit, v.owner);
    }
};

template <> struct Fields<TrackedLeaf> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.entity, v.start, v.end, v.facing, v.x_extent, v.y_extent, v.reach, v.collision);
        if (a.space_fleet_grouping) {
            a(v.parking_room);
            if (a.parking_sides) a(v.parking_side, v.parking_facing);
        }
    }
};

template <> struct Fields<TrackingLayerView> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.start_frame, v.windows);
    }
};

template <> struct Fields<UnitState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.entity_id, v.type_id, v.owner, v.position, v.rotation, v.order, v.purchase_type, v.contained, v.purchase_token, v.barrage_source, v.garrison_enabled);
    }
};

template <> struct Fields<math::Vec2> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.x, v.y);
    }
};

template <> struct Fields<math::Vec3> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.x, v.y, v.z);
    }
};

template <> struct Fields<WeakenRecipient> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.target, v.expires);
    }
};

template <> struct Fields<WeaponState> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.opportunity, v.countdown, v.pulses_left, v.next_muzzle, v.manual, v.turret);
    }
};

template <> struct Fields<ChargedBlastState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.charge_remaining, v.shots_remaining, v.charged_presentation); }
};

template <> struct Fields<DeployPoseState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.on, v.since, v.start_frame); }
};

template <> struct Fields<Mc30Script> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.last_service, v.nearby, v.threat, v.human, v.armed); }
};

template <> struct Fields<WeaponState::TurretState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.target, v.yaw, v.pitch, v.desired_yaw, v.desired_pitch, v.ready, v.rest_started_frame, v.returning_to_rest);
        if (a.turret_power_ups) a(v.power_up_left); }
};

template <> struct Fields<MovePayload> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.destination, v.through_hazards, v.append);
        if (a.final_facing) a(v.final_yaw);
    }
};

template <> struct Fields<session_detail::Waypoint> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.move, v.key, v.repeat); }
};

template <> struct Fields<session_detail::WaypointRoute> {
    static bool has_fleet(const session_detail::WaypointRoute& route) { return route.fleet.has_value(); }
    static void validate(const session_detail::WaypointRoute& route) {
        if (route.fleet_pacing > session_detail::FleetPacing::flying) throw Invalid("invalid fleet pacing");
    }

    template <class A, class T> static void apply(A& a, T& v) {
        a(v.coordinator, v.points, v.active);
        if (a.space_fleet_grouping) {
            a(v.fleet);
            if (has_fleet(v)) {
                a(v.fleet_offset, v.fleet_heading, v.fleet_pacing);
                validate(v);
            }
        }
    }
};

template <> struct Fields<DepartureControl> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.player, v.controller, v.tick, v.basic_ai); }
};

template <> struct Fields<ControllerBinding> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.seat.value, v.player, v.kind, v.active); }
};
template <> struct Fields<ControllerFaction> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.player, v.mode); }
};
template <> struct Fields<BattleControllerPolicy> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.seats, v.factions); }
};

template <> struct Fields<BeaconState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.player, v.type, v.position, v.placed_tick, v.expires_tick, v.sequence); }
};

template <> struct Fields<SnapshotPlayer> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.player_id, v.team_id, v.neutral, v.radar_enabled); }
};

} // namespace eawr::sim::tactical::checkpoint_detail
