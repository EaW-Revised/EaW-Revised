#pragma once

#include "checkpoint_archive_internal.hpp"
#include "checkpoint_fields_internal.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "session_land_internal.hpp"

namespace eawr::sim::tactical::checkpoint_detail {

// Hidden occupants leave the live roster, so the land version fixes their unit layout
// independently of the flags selected for the tactical child state.
inline void configure_land_archive(auto& archive) {
    archive.fire_range_bonuses = true;
    archive.script_invulnerable = true;
    archive.script_view = true;
    archive.reveal_switches = true;
}

template <> struct Fields<session_detail::LandDominationHold> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.player, v.remaining); }
};

template <> struct Fields<session_detail::LandDuel> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.rule, v.bodies, v.roots, v.health, v.goals, v.starts, v.facings, v.travel, v.advanced,
            v.settled, v.correcting, v.outcome, v.variant, v.elapsed, v.hit);
    }
};

template <> struct Fields<LandWeaponClock> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.clip, v.outgoing, v.variant, v.prior_variant, v.blend_ticks, v.step, v.prior_step,
            v.cursor, v.prior, v.blend, v.facing, v.roll, v.last_shot, v.relax_frames);
    }
};
template <> struct Fields<session_detail::LandCombatState> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.targets, v.weapon_clocks); }
};

template <> struct Fields<session_detail::LandTelekinesis> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.target, v.started, v.next_damage); }
};
template <> struct Fields<session_detail::LandWhirlwind> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.started, v.damaged); }
};

template <> struct Fields<session_detail::LandThrow> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.flight, v.target, v.kind, v.position, v.destination, v.returning);
    }
};
template <> struct Fields<session_detail::LandInfected> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.victim, v.source, v.remaining, v.exposure, v.observed); }
};
template <> struct Fields<session_detail::LandAreaAttack> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.target, v.started, v.kind); }
};
template <> struct Fields<session_detail::LandMelee> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.caster, v.target, v.handler, v.started, v.facing, v.attached);
    }
};
template <> struct Fields<session_detail::LandEarthquake> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.channel); }
};
template <> struct Fields<session_detail::LandStunWave> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.wave); }
};
template <> struct Fields<session_detail::LandStunBlast> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.wave); }
};
template <> struct Fields<LandTroopDrop> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.carrier, v.squad, v.company, v.started, v.riders); }
};
template <> struct Fields<session_detail::LandLightning> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.started, v.finish, v.victims); }
};
template <> struct Fields<session_detail::LandBurning> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.unit, v.next_burn, v.next_run, v.every_frame); }
};
template <> struct Fields<session_detail::LandIndigenousSpawner> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.spawner, v.share, v.next_service, v.next_spawn, v.units); }
};
template <> struct Fields<session_detail::LandIndigenousHome> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.unit, v.home, v.leash); }
};
template <> struct Fields<session_detail::LandWander> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.unit, v.next_visit); }
};
template <> struct Fields<session_detail::LandStunned> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.unit, v.until); }
};
template <> struct Fields<session_detail::LandDrain> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.victims, v.charged, v.ready); }
};
template <> struct Fields<session_detail::LandVehicleTheft> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.thief, v.vehicle, v.original, v.started); }
};

template <> struct Fields<session_detail::LandHack> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.root, v.member, v.target, v.finish); }
};
template <> struct Fields<session_detail::LandConversion> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.object, v.original, v.owner, v.started, v.blast); }
};

template <> struct Fields<session_detail::LandConfusion> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.root, v.leader, v.arrival, v.finish, v.applied); }
};
template <> struct Fields<session_detail::LandCable> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.target, v.root, v.started, v.release); }
};

template <> struct Fields<session_detail::LandCharge> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.owner, v.type, v.host, v.point, v.trigger, v.placed, v.armed, v.deadline, v.radius, v.kind, v.caster);
    }
};
template <> struct Fields<session_detail::LandSummon> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.squad); }
};
template <> struct Fields<session_detail::LandSpawnClock> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.caster, v.ready); }
};
template <> struct Fields<session_detail::LandDeployment> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.carrier, v.squad); }
};

template <> struct Fields<session_detail::LandAbilityMotion> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.locomotor, v.deploy, v.jump_phase, v.jump_point, v.projectile, v.jump_frames, v.jump_speed, v.jump_position); }
};

template <> struct Fields<session_detail::LandBaseShield> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.object, v.first_tick, v.state, v.upgraded, v.down_tick); }
};

template <> struct Fields<session_detail::LandShieldCrossing> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.unit, v.shield, v.contact); }
};

template <> struct Fields<session_detail::LandBombardment> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.player, v.available, v.active, v.available_frame, v.next_shot_frame, v.shot, v.salvo, v.distribution_index, v.target);
    }
};

template <> struct Fields<session_detail::LandBomber> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.position, v.end, v.marker, v.pitch, v.state, v.next_fire, v.pulse, v.object);
    }
};

template <> struct Fields<session_detail::LandBombingRun> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.player, v.available, v.active, v.available_frame, v.last_run_frame, v.heading, v.bombers);
    }
};

template <> struct Fields<session_detail::LandLanding> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.sequence, v.owner, v.company, v.position, v.yaw, v.created_frame, v.pool_token, v.seat.value, v.garrison,
            v.phase, v.phase_frame, v.hold_until, v.next_group, v.deployed);
    }
};

template <> struct Fields<LandOccupation> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.object, v.primary_passability, v.secondary_passability, v.primary_cells, v.secondary_cells);
    }
};
template <> struct Fields<LandOccupancy::Checkpoint> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.occupations, v.changed, v.revision); }
};
template <> struct Fields<LandPathRequest> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.entity, v.mask, v.start, v.end, v.radius, v.width, v.detour_ratio, v.trivial, v.smooth,
            v.blocked_cells, v.collision_cells, v.allow_collision_edges);
    }
};
template <> struct Fields<LandPath> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.status, v.nodes, v.length); }
};
template <> struct Fields<LandPathStats> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.entity, v.work, v.pops, v.expansions, v.pushes, v.evaluations, v.width_cells, v.sight_cells, v.restarts);
    }
};
template <> struct Fields<LandSearch::Node> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.cell, v.g, v.direction, v.closed); }
};
template <> struct Fields<LandSearch::Entry> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.f, v.g, v.cell); }
};
template <> struct Fields<LandSearch::Checkpoint> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.request, v.phase, v.pass, v.needs_validation, v.restarts, v.waited, v.stats, v.pass_work_base, v.nodes, v.open,
            v.cells, v.kept, v.smooth_anchor, v.smooth_low, v.smooth_high, v.smooth_step, v.check_index, v.smooth_mode, v.result);
    }
};
template <> struct Fields<LandFormationSlot> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.id, v.offset); }
};
template <> struct Fields<LandFormationOrder> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.lead, v.request, v.heading, v.slots); }
};
template <> struct Fields<session_detail::LandWalkingMember> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.slot, v.centre_segments, v.current_segment); }
};
template <> struct Fields<session_detail::LandWalkingFormation> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.centre, v.slots); }
};
template <> struct Fields<units::LandCompanyMember> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.type, v.kind, v.locomotor, v.movement_class, v.create_team, v.named_hero, v.generic_hero,
            v.unique_ground_unit, v.max_speed);
    }
};
template <> struct Fields<LandLocomotionProfile> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.maximum_speed, v.acceleration, v.deceleration, v.turn_rate, v.radius, v.walk_transition, v.collision_class,
            v.min_speed_fraction_for_turn, v.close_enough_angle, v.start_clock, v.start_clip_ticks,
            v.secondary_angle, v.secondary_min, v.secondary_max, v.secondary_in_place);
    }
};
template <> struct Fields<LandMotionGates> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.start_almost_finished, v.stop_point, v.stop_almost_finished, v.turn_almost_finished,
            v.animation_prevents_movement, v.deployment_almost_finished, v.turret_aligned);
    }
};
template <> struct Fields<LandPivotStep> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.clip, v.elapsed, v.rate, v.exit_after_step); }
};
inline bool stores_braking_step(const LandWalkerMotion& motion) { return motion.pivot_ticks[0] != 0; }
inline bool stores_move_step(const LandWalkerMotion& motion) { return motion.frames[1] != 0; }
template <> struct Fields<LandWalkerMotion> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.frames, v.steps, v.pivot_rate, v.pivot_ticks, v.pivot, v.cursor, v.variant, v.turn_only);
        if (stores_braking_step(v)) a(v.prior_step);
        if (stores_move_step(v)) a(v.move_step);
    }
};
template <> struct Fields<LandMovingMember> {
    // Section 28 keeps the base row intact and writes the stride after the ongoing effects.
    template <class A, class T> static void stride(A& a, T& v) { a(v.walker, v.hover, v.settling); }
    // The end of the base row: only a flying member has a leg, and only a leg that is not `none` a height and a length.
    template <class A, class T, class Leg, class Length>
    static void strafe(A& a, const T& member, Leg& leg, Length& height, Length& length) {
        if (!member.flying()) return;
        a(leg);
        if (leg != LandStrafeLeg::none) a(height, length);
    }
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.object, v.squad, v.source, v.profile, v.mask, v.position, v.slot, v.facing, v.speed, v.stop_velocity,
            v.transition_frame, v.deployment_frame, v.state, v.gates, v.collision_class, v.pass_admitted,
            v.path_around_admitted, v.offset_compatible, v.terrain_blocked, v.assigned_speed, v.collision_speed,
            v.collision_lock, v.terrain_target, v.escape_aligned_admitted, v.escape_opposed_admitted, v.progress,
            v.next_node, v.temporary_next, v.hard_x, v.hard_y, v.gap, v.straggler_best_lag, v.secondary_facing);
        strafe(a, v, v.strafe_leg, v.strafe_height, v.strafe_length);
    }
};
template <> struct Fields<LandMovingSquad> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.object, v.position, v.facing, v.maximum_speed, v.speed, v.rear_extent, v.path, v.next_node, v.order,
            v.following_start, v.progress, v.yielding_to, v.blocker_progress, v.has_formation, v.formation_length,
            v.temporary_path, v.temporary_next, v.temporary_first, v.temporary_second, v.generic_team, v.turning,
            v.mapped_axis, v.has_mapped, v.straggler_wait_remaining, v.collision_class, v.jiggle, v.terrain_blocked,
            v.terrain_target, v.assigned_speed, v.collision_speed, v.turn_start_heading, v.awaiting_splice, v.formation,
            v.formation_slot);
    }
};
// Version 16 (G-04..G-09): the garrison records. Hidden occupants are archived with the whole live-unit field list.
// Version 62 (LC-38): a walking entrant's tick of its last failed walk to the entrance (optional u64) follows its fade frames.
template <> struct Fields<LandMovement::DetachedSquad> {
    template <class A, class T> static void apply(A& a, T& v) { a(v.squad, v.members); }
};
template <> struct Fields<session_detail::LandGarrisonEntry> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.entrant, v.host, v.host_type, v.bone, v.value, v.phase, v.hovering_host, v.fade_frames, v.unplanned,
            v.host_position, v.host_facing, v.request, v.target, v.detached, v.hidden);
    }
};
template <> struct Fields<LandContactSettings> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.complexity_quota, v.reset_interval, v.prediction_seconds, v.minimum_prediction_distance, v.stopped_overlap);
    }
};
template <> struct Fields<LandContact> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.first, v.second, v.primary, v.route_actor, v.recorded_member, v.kind, v.state, v.search, v.route,
            v.score, v.terrain_target, v.first_speed_limit, v.second_speed_limit, v.deadlock_remaining,
            v.search_passes, v.first_progress, v.second_progress, v.charged_nodes, v.first_stopped,
            v.second_stopped, v.search_succeeded, v.installed, v.motion_observed, v.retry_failed,
            v.retry_remaining, v.restart_tick);
    }
};
template <> struct Fields<LandMovement::Checkpoint> {
    template <class A, class T> static void apply(A& a, T& v) {
        a(v.tick, v.squads, v.members, v.contact_settings, v.contacts, v.contact_complexity,
            v.last_contact_frame, v.contacts_serviced);
    }
};

} // namespace eawr::sim::tactical::checkpoint_detail
