#include "../math/wide.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "motion_internal.hpp"
#include "rocket_internal.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <string>
#include <utility>

namespace eawr::sim::tactical::detail {
namespace {

using math::Fixed;

// Rounded Q24 arithmetic that keeps its first failure.
struct Arithmetic {
    std::optional<core::Diagnostic> error;

    template <typename T>
    T take(core::Result<T> value) {
        if (!value) {
            if (!error) error = value.error();
            return T{};
        }
        return value.value();
    }
};

[[nodiscard]] Fixed absolute(const Fixed value) noexcept { return Fixed::from_raw(std::llabs(value.raw())); }

// DG-37: whether the start, the end or the midpoint of the step lies strictly within `radius` of
// `centre`; exact (squares in 192 bits).
[[nodiscard]] bool within_sphere(const math::Vec3& centre, const Fixed radius, const math::Vec3& from, const math::Vec3& to) {
    namespace wide = math::detail;
    const auto limit = wide::multiply_u64(wide::unsigned_magnitude(radius.raw()), wide::unsigned_magnitude(radius.raw()));
    const auto inside = [&](const math::Vec3& point) {
        wide::UInt192 total{};
        for (const auto& [a, b] : {std::pair{point.x, centre.x}, std::pair{point.y, centre.y}, std::pair{point.z, centre.z}}) {
            const auto d = wide::unsigned_magnitude(a.raw() - b.raw());
            static_cast<void>(wide::add_magnitude(total, wide::multiply_u64(d, d)));
        }
        return wide::compare(total, limit) < 0;
    };
    const auto mid = [](const Fixed a, const Fixed b) { return Fixed::from_raw(a.raw() + (b.raw() - a.raw()) / 2); };
    return inside(from) || inside(to) || inside(math::Vec3{mid(from.x, to.x), mid(from.y, to.y), mid(from.z, to.z)});
}

// DG-37: the collision box placed by `transform` and made axis-aligned (a turned box grows: each
// world half extent is the sum over the model axes of |rotation| x half extent), and its largest
// half extent.
struct WorldBox {
    CollisionBox box{};
    Fixed largest_half{};
};

[[nodiscard]] WorldBox world_box(Arithmetic& q, const CollisionBox& box, const math::Mat3x4& transform) {
    const std::array<Fixed, 3> low{box.min.x, box.min.y, box.min.z};
    const std::array<Fixed, 3> high{box.max.x, box.max.y, box.max.z};
    std::array<Fixed, 3> centre{};
    std::array<Fixed, 3> half{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        centre[axis] = Fixed::from_raw((low[axis].raw() + high[axis].raw()) / 2);
        half[axis] = Fixed::from_raw((high[axis].raw() - low[axis].raw()) / 2);
    }
    WorldBox result;
    std::array<Fixed, 3> world_low{};
    std::array<Fixed, 3> world_high{};
    const auto& m = transform.rows;
    for (std::size_t row = 0; row < 3; ++row) {
        Fixed at = m[row][3];
        Fixed extent{};
        for (std::size_t column = 0; column < 3; ++column) {
            at = q.take(math::add(at, q.take(math::multiply(m[row][column], centre[column]))));
            extent = q.take(math::add(extent, q.take(math::multiply(absolute(m[row][column]), half[column]))));
        }
        world_low[row] = q.take(math::subtract(at, extent));
        world_high[row] = q.take(math::add(at, extent));
        result.largest_half = std::max(result.largest_half, extent);
    }
    result.box = CollisionBox{math::Vec3{world_low[0], world_low[1], world_low[2]},
        math::Vec3{world_high[0], world_high[1], world_high[2]}};
    return result;
}

// The world frame itself: identity rotation, no translation.
const math::Mat3x4 placed_at_origin{{{{Fixed::from_raw(Fixed::scale), Fixed{}, Fixed{}, Fixed{}},
    {Fixed{}, Fixed::from_raw(Fixed::scale), Fixed{}, Fixed{}}, {Fixed{}, Fixed{}, Fixed::from_raw(Fixed::scale), Fixed{}}}}};

using motion_detail::whole;

// FoC's facing difference: degrees wrapped to (-180, 180].
[[nodiscard]] Fixed wrap_difference(const Fixed degrees) noexcept {
    constexpr std::int64_t full = 360 * Fixed::scale;
    constexpr std::int64_t half = 180 * Fixed::scale;
    std::int64_t raw = degrees.raw() % full;
    if (raw > half) {
        raw -= full;
    } else if (raw <= -half) {
        raw += full;
    }
    return Fixed::from_raw(raw);
}

struct Facing {
    Fixed yaw{};
    Fixed pitch{};
};

// MS-02: the facing from `from` toward `to`, FoC's way: yaw in [0, 360) from the planar
// direction (0 with no planar part), pitch = -atan2(dz, planar distance), so a point above has
// a negative pitch (0 with no height difference).
[[nodiscard]] Facing facing_toward(motion_detail::Calc& calc, const math::Vec3& from, const math::Vec3& to) {
    Facing facing;
    const auto dx = calc.sub(to.x, from.x);
    const auto dy = calc.sub(to.y, from.y);
    const auto dz = calc.sub(to.z, from.z);
    if (dx.raw() != 0 || dy.raw() != 0) {
        facing.yaw = calc.atan2_deg(dy, dx);
        if (facing.yaw.raw() < 0) facing.yaw = calc.add(facing.yaw, whole(360));
    }
    if (dz.raw() != 0) {
        facing.pitch = calc.neg(calc.atan2_deg(dz, calc.length(dx, dy)));
    }
    return facing;
}

// The unit direction of a facing: the x axis turned by the pitch about y, then by the yaw about z.
[[nodiscard]] math::Vec3 direction(motion_detail::Calc& calc, const Fixed yaw, const Fixed pitch) {
    const auto cos_pitch = calc.cos_deg(pitch);
    return math::Vec3{calc.mul(cos_pitch, calc.cos_deg(yaw)), calc.mul(cos_pitch, calc.sin_deg(yaw)),
        calc.neg(calc.sin_deg(pitch))};
}

[[nodiscard]] math::Vec3 scaled(motion_detail::Calc& calc, const math::Vec3& value, const Fixed factor) {
    return math::Vec3{calc.mul(value.x, factor), calc.mul(value.y, factor), calc.mul(value.z, factor)};
}

// MS-04: one frame's turn, at most `rate` degrees in yaw and in pitch, the short way.
[[nodiscard]] Facing turned(motion_detail::Calc& calc, const Facing& current, const Facing& wanted, const Fixed rate) {
    const auto limit = [&](const Fixed difference) {
        return std::clamp(wrap_difference(difference), calc.neg(rate), rate);
    };
    Facing next;
    next.yaw = calc.add(current.yaw, limit(calc.sub(wanted.yaw, current.yaw)));
    if (next.yaw >= whole(360)) {
        next.yaw = calc.sub(next.yaw, whole(360));
    } else if (next.yaw.raw() < 0) {
        next.yaw = calc.add(next.yaw, whole(360));
    }
    next.pitch = calc.add(current.pitch, limit(calc.sub(wanted.pitch, current.pitch)));
    if (next.pitch >= whole(360)) {
        next.pitch = calc.sub(next.pitch, whole(360));
    } else if (next.pitch <= whole(-360)) {
        next.pitch = calc.add(next.pitch, whole(360));
    }
    return next;
}

// MS-03/07, WWP-64/72: steering uses the target hardpoint, else its height-adjusted position, plus
// its offset turned by the target's rotation when every part of the offset is nonzero.
[[nodiscard]] math::Vec3 homing_point(motion_detail::Calc& calc, const CombatUnit& target,
    const std::uint32_t target_hardpoint, const math::Vec3& o) {
    math::Vec3 local{};
    bool on_hardpoint = false;
    if (target_hardpoint != no_hardpoint && target.profile != nullptr) {
        for (const auto& hardpoint : target.profile->hardpoints) {
            if (hardpoint.hardpoint == target_hardpoint) {
                local = hardpoint.position;
                on_hardpoint = true;
                break;
            }
        }
    }
    const bool offset = o.x.raw() != 0 && o.y.raw() != 0 && o.z.raw() != 0;
    if (offset) {
        local = math::Vec3{calc.add(local.x, o.x), calc.add(local.y, o.y), calc.add(local.z, o.z)};
    }
    auto adjusted = target.position;
    if (!on_hardpoint && target.profile != nullptr) adjusted.z = calc.add(adjusted.z, target.profile->ranged_target_z_adjust);
    if (!on_hardpoint && !offset) return adjusted;
    const auto& m = target.transform.rows;
    const auto row = [&](const std::size_t i, const Fixed origin) {
        return calc.add(origin, calc.add(calc.add(calc.mul(m[i][0], local.x), calc.mul(m[i][1], local.y)), calc.mul(m[i][2], local.z)));
    };
    return math::Vec3{row(0, adjusted.x), row(1, adjusted.y), row(2, adjusted.z)};
}

} // namespace

core::Result<void> ProjectileDefenceRegistry::rebuild(std::vector<ProjectileDefenceSource> registered) {
    std::vector<SpaceBody> bodies;
    math::Fixed extent{};
    for (std::size_t slot = 0; slot < registered.size(); ++slot) {
        const auto& source = registered[slot];
        const auto radius = source.radius();
        if (radius.raw() < 0 || radius > whole(max_combat_distance)) return core::Result<void>::failure(
            diagnostic(diagnostic_codes::invalid_setup, "projectile defence radius out of range"));
        auto height = math::subtract(source.adjusted_position.z, source.position.z);
        if (!height) return core::Result<void>::failure(height.error());
        if (height.value() < whole(-max_combat_distance) || height.value() > whole(max_combat_distance)) {
            return core::Result<void>::failure(diagnostic(diagnostic_codes::invalid_setup, "projectile defence height out of range"));
        }
        auto bound = math::add(radius, absolute(height.value()));
        if (!bound) return core::Result<void>::failure(bound.error());
        extent = std::max(extent, bound.value());
        bodies.push_back({slot + 1, source.owner, source.position});
    }
    auto built = SpaceIndex::build(bodies);
    if (!built) return core::Result<void>::failure(built.error());
    sources = std::move(registered); index = std::move(built).value(); query_radius = extent;
    return core::Result<void>::success();
}

std::vector<std::size_t> ProjectileDefenceRegistry::candidates(const math::Vec3& position,
    std::uint64_t* const inspected) const {
    if (sources.empty()) return {};
    std::vector<std::uint32_t> positions;
    index.box_positions(position, {query_radius, query_radius, query_radius}, positions, inspected);
    std::sort(positions.begin(), positions.end());
    std::vector<std::size_t> result;
    result.reserve(positions.size());
    for (const auto ordinal : positions) result.push_back(ordinal);
    return result;
}

core::Result<Projectile> launch_projectile(const CombatEvent& shot, const ShotProfile& profile, const PlayerId owner,
    const bool allow_diminishing_firepower, const std::uint64_t id, const math::Vec3& offset, const math::Fixed target_radius) {
    Arithmetic q;
    Projectile projectile;
    projectile.id = id;
    if (profile.appearance_delay_frames != 0) {
        if (shot.tick > std::numeric_limits<std::uint64_t>::max() - profile.appearance_delay_frames) {
            return core::Result<Projectile>::failure(diagnostic(diagnostic_codes::invalid_setup, "projectile appearance frame overflow"));
        }
        projectile.muzzle_delay_until = shot.tick + profile.appearance_delay_frames;
    }
    projectile.shooter = shot.shooter;
    projectile.owner = owner;
    projectile.weapon = shot.weapon;
    projectile.target = shot.target;
    projectile.target_hardpoint = shot.target_hardpoint;
    projectile.position = shot.origin;
    projectile.speed = profile.speed;
    projectile.turn_rate = profile.turn_rate;
    projectile.damage = profile.damage;
    projectile.blast = profile.blast;
    projectile.combat_mod = profile.combat_mod;
    projectile.damage_delay = profile.damage_delay;
    projectile.damages_random_hardpoints = profile.damages_random_hardpoints;
    projectile.acceleration = profile.acceleration;
    projectile.damage_type = profile.damage_type;
    projectile.shield_damage = profile.shield_damage;
    projectile.hitpoint_damage = profile.hitpoint_damage;
    // EN-07, IS-01 (#561): an ion shot drains energy and stuns what it hits.
    projectile.energy_damage = profile.energy_damage;
    projectile.disable_engines_frames = profile.disable_engines_frames;
    projectile.ion_stun = profile.ion_stun;
    // DG-05: the shooter's mode flag and the projectile's internal damage type, both snapshotted at
    // the shot (docs/behaviour/space-damage.md DP-05).
    projectile.allow_diminishing_firepower = allow_diminishing_firepower;
    projectile.internal_damage_misc = profile.internal_damage_misc;
    // DG-22: it flies straight at the (scattered) aim point at Max_Speed per frame.
    const math::Vec3 delta{q.take(math::subtract(shot.aim.x, shot.origin.x)),
        q.take(math::subtract(shot.aim.y, shot.origin.y)), q.take(math::subtract(shot.aim.z, shot.origin.z))};
    const auto distance = q.take(math::length(delta));
    if (distance.raw() > 0) {
        const auto scale = q.take(math::divide(profile.speed, distance));
        projectile.step = math::Vec3{q.take(math::multiply(delta.x, scale)), q.take(math::multiply(delta.y, scale)),
            q.take(math::multiply(delta.z, scale))};
    }
    // RFL-15 / OW-04: an explicit launch direction supplies creation facing, independently of aim. Any nonzero launch does, so
    // only two producers may set it (both in UnitCombat::attempt): a facing-only object weapon and a ROCKET flight.
    const bool launched = shot.launch != math::Vec3{};
    if (launched) {
        projectile.step = math::Vec3{q.take(math::multiply(shot.launch.x, profile.speed)),
            q.take(math::multiply(shot.launch.y, profile.speed)), q.take(math::multiply(shot.launch.z, profile.speed))};
    }
    // DG-23: travel includes the target's soft radius and the origin-to-aim height difference.
    projectile.max_travel = q.take(math::add(q.take(math::add(profile.max_travel, target_radius)), absolute(delta.z)));
    if (profile.flight) {
        if (!valid_flight(*profile.flight) || (profile.homing && is_rocket(profile.flight->kind))) {
            return core::Result<Projectile>::failure(diagnostic(diagnostic_codes::invalid_setup,
                "unsupported flight profile or rocket classified as homing (WAD-04)"));
        }
        projectile.flight = FlightState{};
        projectile.flight->profile = *profile.flight;
        projectile.flight->origin = shot.origin;
        projectile.flight->aim = shot.facing_only ? math::Vec3{} : shot.aim; // OW-04: untouched creation output.
    }
    const bool grenade = profile.flight && profile.flight->kind == FlightKind::grenade;
    if (grenade) {
        // WPJ-43: the weapon gives the launch velocity over Max_Speed; a thrown object without one is solved for its aim.
        if (!launched) {
            if (const auto lob = grenade_lob(*profile.flight, profile.speed, shot.origin, shot.aim)) {
                const auto planar = q.take(math::length(math::Vec2{delta.x, delta.y}));
                const auto along = q.take(math::multiply(lob->speed, lob->cosine));
                const auto part = [&](const math::Fixed side) {
                    return planar.raw() == 0 ? math::Fixed{} : q.take(math::multiply(q.take(math::divide(side, planar)), along));
                };
                projectile.step = math::Vec3{part(delta.x), part(delta.y), q.take(math::multiply(lob->speed, lob->sine))};
            }
        }
        projectile.speed = q.take(math::length(projectile.step));
        // Position after n frames is v n - g n^2 / 2: the first frame loses half the gravity, every later one all of it.
        projectile.step.z = q.take(math::subtract(projectile.step.z, math::Fixed::from_raw(profile.flight->gravity().raw() / 2)));
    }
    if (q.error) return core::Result<Projectile>::failure(*q.error);
    // MS-02: a homing projectile faces the aim point and holds its target.
    if (grenade) {
        projectile.turn_rate = {}; // WPJ-43: it faces along its flight; Max_Rate_Of_Turn is not read
    } else if (profile.homing || profile.turn_rate.raw() > 0) {
        motion_detail::Calc calc;
        const auto facing = launched ? facing_toward(calc, {}, shot.launch) : facing_toward(calc, shot.origin, shot.aim);
        projectile.homing = profile.homing;
        projectile.locked = profile.homing && shot.target != invalid_entity_id;
        projectile.turn_rate = profile.turn_rate;
        projectile.yaw = facing.yaw;
        projectile.pitch = facing.pitch;
        projectile.offset = offset;
        if (profile.homing) projectile.step = scaled(calc, direction(calc, facing.yaw, facing.pitch), profile.speed);
        if (!calc.ok()) return core::Result<Projectile>::failure(calc.error("missile launch"));
    }
    return core::Result<Projectile>::success(projectile);
}

core::Result<Projectile> redirect_projectile(Projectile& original,
    const ShotProfile& projectile_type, const ProjectileRedirect& request) {
    if (!request.source || request.new_id == 0 || request.new_id == original.id
        || (request.add_pitch && (request.pitch_draw < whole(-60) || request.pitch_draw > whole(30)))) {
        return core::Result<Projectile>::failure(diagnostic(diagnostic_codes::invalid_setup, "invalid projectile redirect request"));
    }
    motion_detail::Calc calc;
    Facing facing = original.homing || original.turn_rate.raw() > 0
        ? Facing{original.yaw, original.pitch} : facing_toward(calc, {}, original.step);
    math::Vec3 aim{};
    if (request.target) {
        const auto& target = *request.target;
        aim = target.position;
        if (target.profile) aim.z = calc.add(aim.z, target.profile->ranged_target_z_adjust);
        // WPJ-08 can brake a shot to a stop; without a flight time it leads nothing.
        const auto time = original.speed.raw() > 0 ? calc.div(calc.length(math::Vec3{
            calc.sub(aim.x, original.position.x), calc.sub(aim.y, original.position.y), calc.sub(aim.z, original.position.z)}), original.speed) : Fixed{};
        aim = math::Vec3{calc.add(aim.x, calc.mul(calc.sub(target.position.x, target.previous_position.x), time)),
            calc.add(aim.y, calc.mul(calc.sub(target.position.y, target.previous_position.y), time)),
            calc.add(aim.z, calc.mul(calc.sub(target.position.z, target.previous_position.z), time))};
        facing = facing_toward(calc, original.position, aim);
    } else {
        facing.yaw = wrap_difference(calc.add(calc.add(facing.yaw, whole(180)), request.yaw_spread_draw));
        if (facing.yaw.raw() < 0) facing.yaw = calc.add(facing.yaw, whole(360));
        facing.pitch = request.add_pitch ? request.pitch_draw : Fixed{};
        const auto ahead = scaled(calc, direction(calc, facing.yaw, facing.pitch), whole(1));
        aim = {calc.add(original.position.x, ahead.x), calc.add(original.position.y, ahead.y), calc.add(original.position.z, ahead.z)};
    }
    const bool rocket = projectile_type.flight && is_rocket(projectile_type.flight->kind);
    if (rocket) {
        // WPJ-42: the redirect endpoint is 300 units ahead in XY, independent of pitch.
        aim = {calc.add(original.position.x, calc.mul(whole(300), calc.cos_deg(facing.yaw))),
            calc.add(original.position.y, calc.mul(whole(300), calc.sin_deg(facing.yaw))), original.position.z};
    }
    if (!calc.ok()) return core::Result<Projectile>::failure(calc.error("projectile redirect"));
    CombatEvent shot;
    shot.shooter = request.source->id; shot.target = request.target ? request.target->id : invalid_entity_id;
    shot.target_hardpoint = no_hardpoint; shot.weapon = original.weapon; shot.origin = original.position; shot.aim = aim;
    auto profile = projectile_type; profile.appearance_delay_frames = 0;
    profile.damage = original.damage; profile.damage_type = original.damage_type;
    auto created = launch_projectile(shot, profile, request.source->owner, true, request.new_id, {});
    if (!created) return created;
    auto& redirected = created.value();
    redirected.profile_key = original.profile_key;
    redirected.reflected = original.profile_key.has_value();
    redirected.internal_damage_misc = false; // WPJ-42: redirected damage bypasses the misc gate
    redirected.max_travel = projectile_type.max_travel;
    redirected.yaw = facing.yaw; redirected.pitch = facing.pitch;
    redirected.step = scaled(calc, direction(calc, facing.yaw, facing.pitch), redirected.speed);
    if (!calc.ok()) return core::Result<Projectile>::failure(calc.error("projectile redirect facing"));
    if (rocket) original.max_travel = whole(300);
    return created;
}

core::Result<RedirectReaction> redirect_blaster_reaction(const Projectile& original, const ShotProfile& shot,
    const SpecialAbilityProfile& handler, const CombatUnit& defender, const CombatUnit& attacker,
    const std::uint64_t new_id, CombatRandom& random, CombatRandom& direction_random, const bool defender_moving) {
    using Result = core::Result<RedirectReaction>;
    RedirectReaction reaction;
    if (!shot.redirect_blockable || handler.kind != SpecialAbilityKind::redirect_blaster) return Result::success(reaction);
    motion_detail::Calc calc;
    // WRB-07: the shot's heading against the defender's. With the arc at 360 degrees the margin is zero and
    // every shot is reacted to; a narrower arc ignores shots that travel within the margin of its facing.
    const auto margin = calc.div(calc.sub(whole(360), handler.reaction_arc), whole(2));
    if (margin.raw() > 0) {
        const auto shot_yaw = facing_toward(calc, {}, original.step).yaw;
        const auto forward = math::Vec3{defender.transform.rows[0][0], defender.transform.rows[1][0], Fixed{}};
        const auto defender_yaw = facing_toward(calc, {}, forward).yaw;
        const auto difference = wrap_difference(calc.sub(defender_yaw, shot_yaw));
        if (!calc.ok()) return Result::failure(calc.error("redirect blaster arc"));
        if (difference.raw() > -margin.raw() && difference.raw() < margin.raw()) return Result::success(reaction);
    }
    if (!calc.ok()) return Result::failure(calc.error("redirect blaster arc"));
    const auto roll = [&](const Fixed chance) {
        // A uniform Q24 value in [0, 1): the shot is deflected when it falls below the chance. WRB-09: the
        // roll is always drawn, so a zero chance still consumes its draw.
        const auto draw = random.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1));
        return static_cast<std::int64_t>(draw) < chance.raw();
    };
    ProjectileRedirect request;
    request.new_id = new_id;
    request.source = &defender;
    Projectile at_contact = original;
    // WRB-10: a redirect with a target aims at its position, extrapolated over the flight time.
    if (roll(handler.redirect_chance)) {
        request.target = &attacker;
        auto created = redirect_projectile(at_contact, shot, request);
        if (!created) return Result::failure(created.error());
        reaction.blocked = !defender_moving; // WRB-03/08: creation precedes the movement failure
        reaction.created = std::move(created.value());
        return Result::success(std::move(reaction));
    }
    if (!roll(handler.block_chance)) return Result::success(reaction);
    // WRB-10: a block turns the shot around, its yaw spread up to the authored angle either way, and half of
    // them pitch it between -60 and 30 degrees.
    request.yaw_spread_draw = Fixed::from_raw(direction_random.symmetric_raw(handler.max_redirect_angle.raw()));
    request.add_pitch = direction_random.uniform(0, static_cast<std::uint32_t>(Fixed::scale - 1)) < static_cast<std::uint32_t>(Fixed::scale / 2);
    if (request.add_pitch) {
        request.pitch_draw = Fixed::from_raw(-60 * Fixed::scale
            + static_cast<std::int64_t>(direction_random.uniform(0, static_cast<std::uint32_t>(90 * Fixed::scale))));
    }
    auto created = redirect_projectile(at_contact, shot, request);
    if (!created) return Result::failure(created.error());
    reaction.blocked = !defender_moving; // WRB-03/08: the shot still flies; damage and sound are not cancelled
    reaction.created = std::move(created.value());
    return Result::success(std::move(reaction));
}

core::Result<ProjectileStep> stick_projectile(const CombatWorld& world, ProjectileStep flight) {
    const bool ground = flight.expired && flight.expiry_reason == ProjectileExpiryReason::ground_contact;
    if (!flight.hit && !ground) return core::Result<ProjectileStep>::success(std::move(flight));
    auto& bomb = flight.projectile;
    Arithmetic q;
    const auto* host = flight.hit ? world.find(*flight.hit) : nullptr;
    bomb.target = host ? host->id : invalid_entity_id;
    bomb.target_hardpoint = no_hardpoint;
    bomb.position = flight.contact;
    bomb.offset = {};
    if (host) {
        const math::Vec3 away{q.take(math::subtract(bomb.position.x, host->position.x)),
            q.take(math::subtract(bomb.position.y, host->position.y)), q.take(math::subtract(bomb.position.z, host->position.z))};
        const auto& m = host->transform.rows;
        const auto axis = [&](const std::size_t column) {
            return q.take(math::dot(math::Vec3{m[0][column], m[1][column], m[2][column]}, away));
        };
        bomb.offset = {axis(0), axis(1), axis(2)};
    }
    if (q.error) return core::Result<ProjectileStep>::failure(*q.error);
    // Its step ends here, so it keeps the facing it landed with.
    motion_detail::Calc calc;
    const auto facing = facing_toward(calc, {}, bomb.step);
    if (!calc.ok()) return core::Result<ProjectileStep>::failure(calc.error("stuck grenade facing"));
    bomb.yaw = facing.yaw;
    bomb.pitch = facing.pitch;
    bomb.locked = true;
    bomb.step = {};
    bomb.speed = {};
    flight.hit.reset();
    flight.mesh_hardpoint = no_hardpoint;
    flight.meshed = false;
    flight.expired = false;
    flight.expiry_reason = ProjectileExpiryReason::none;
    return core::Result<ProjectileStep>::success(std::move(flight));
}

core::Result<ProjectileStep> hold_stuck_projectile(const CombatWorld& world, const Projectile& projectile) {
    ProjectileStep held;
    held.projectile = projectile;
    held.from = projectile.position;
    if (const auto* host = projectile.target != invalid_entity_id ? world.find(projectile.target) : nullptr) {
        const auto point = math::transform_point(host->transform, projectile.offset);
        if (!point) return core::Result<ProjectileStep>::failure(point.error());
        held.projectile.position = point.value();
    }
    held.contact = held.projectile.position;
    return core::Result<ProjectileStep>::success(std::move(held));
}

core::Result<ProjectileStep> step_projectile(const CombatWorld& world, const Projectile& projectile,
    ProjectileScratch& scratch, MeshCollisionWork* const mesh_work, const RocketPathPolicy* path_policy) {
    Arithmetic q;
    ProjectileStep result;
    result.projectile = projectile;
    result.from = projectile.position;
    const auto terminal_refusal = [&](core::Diagnostic error) {
        // RFL-09: no invented collision segment, and no partially rebuilt route.
        result.projectile = projectile;
        result.projectile.travelled = q.take(math::add(projectile.travelled, projectile.speed));
        result.expired = true;
        result.expiry_reason = ProjectileExpiryReason::rocket_path_exhausted;
        result.path_diagnostic = std::move(error);
        if (q.error) return core::Result<ProjectileStep>::failure(*q.error);
        return core::Result<ProjectileStep>::success(std::move(result));
    };
    const RocketPathPolicy policy = path_policy ? *path_policy : RocketPathPolicy{};
    const auto note_estimate = [&](const RocketPathWork& work) {
        if (work.midpoint_estimates && !result.path_diagnostic) result.path_diagnostic = diagnostic(
            diagnostic_codes::resource_limit, "rocket type "
            + (projectile.profile_key ? std::to_string(projectile.profile_key->type) : std::string("unbound"))
            + " projectile " + std::to_string(projectile.id)
            + ": Q24 midpoint nonprogress; two-chord estimates " + std::to_string(work.midpoint_estimates)
            + ", observed controls " + std::to_string(work.control_points)
            + ", arc visits " + std::to_string(work.arc_visits));
    };
    if (projectile.explosion_requested) {
        result.expired = true;
        result.expiry_reason = ProjectileExpiryReason::explicit_request;
        return core::Result<ProjectileStep>::success(std::move(result));
    }
    // WAD-37/40: equality makes it visible but still does not move it. The source resets
    // flight age on that equality frame, so path age begins with the next movement.
    if (projectile.muzzle_delay_until != 0 && world.frame <= projectile.muzzle_delay_until) {
        return core::Result<ProjectileStep>::success(std::move(result));
    }
    // WPJ-08: one eligible service adds the acceleration before the category's motion; speed never falls below zero. The
    // upper bound is the segment test's (max_mesh_extent), not a retail value. A rocket still builds its path from the
    // launch step, so the new speed reaches the projectile only after that.
    auto speed = projectile.speed;
    if (projectile.acceleration.raw() != 0) {
        speed = std::clamp(q.take(math::add(projectile.speed, projectile.acceleration)), Fixed{},
            std::max(projectile.speed, whole(max_mesh_extent)));
    }
    std::optional<math::Vec3> path_point;
    if (result.projectile.flight) {
        auto& flight = *result.projectile.flight;
        ++flight.age_frames;
        // WPJ-43 / WPJ-19: the first frame keeps the launch step.
        if (flight.age_frames > 1 && flight.profile.gravity().raw() > 0)
            result.projectile.step.z = q.take(math::subtract(projectile.step.z, flight.profile.gravity()));
        if (is_rocket(flight.profile.kind)) {
            if (!flight.path_initialized) {
                CombatRandom random(world.seed, world.frame, projectile.id, rocket_path_slot);
                RocketPathWork work;
                auto prepared = is_land_rocket(flight.profile.kind)
                    ? prepare_land_rocket_path(result.projectile, world.land_terrain, &random, &work, policy)
                    : prepare_rocket_path(result.projectile, &random, &work, policy);
                if (!prepared) {
                    if (prepared.error().code == diagnostic_codes::resource_limit) return terminal_refusal(prepared.error());
                    return core::Result<ProjectileStep>::failure(prepared.error());
                }
                note_estimate(work);
            }
            flight.path_distance = q.take(math::add(flight.path_distance, speed));
            auto point = rocket_point(flight, flight.path_distance);
            if (!point) return core::Result<ProjectileStep>::failure(point.error());
            if (!point.value()) {
                // RFL-06 / WAD-04: exhausted lookup forces terminal advancement at
                // the current pose without another collision query or snapping to aim.
                result.projectile.speed = speed;
                result.projectile.travelled = q.take(math::add(projectile.travelled, speed));
                result.expired = true;
                result.expiry_reason = ProjectileExpiryReason::rocket_path_exhausted;
                if (q.error) return core::Result<ProjectileStep>::failure(*q.error);
                return core::Result<ProjectileStep>::success(std::move(result));
            }
            path_point = *point.value();
            result.projectile.step = {q.take(math::subtract(path_point->x, projectile.position.x)),
                q.take(math::subtract(path_point->y, projectile.position.y)),
                q.take(math::subtract(path_point->z, projectile.position.z))};
        }
    }
    result.projectile.speed = speed;
    if (!path_point && speed != projectile.speed && projectile.speed.raw() > 0) {
        const auto rescaled = [&](const Fixed part) {
            return q.take(math::divide(q.take(math::multiply(part, speed)), projectile.speed));
        };
        result.projectile.step = {rescaled(projectile.step.x), rescaled(projectile.step.y), rescaled(projectile.step.z)};
    }
    // MS-03 to MS-05: a homing projectile that holds its target turns toward it, then flies along
    // its new facing; once the target has left it keeps its last facing and never takes another.
    if (projectile.homing && projectile.locked) {
        const auto* target = world.find(projectile.target);
        if (target == nullptr) {
            result.projectile.locked = false;
        } else if (!target->sensor_jammed) {
            motion_detail::Calc calc;
            const auto wanted = facing_toward(calc, projectile.position, homing_point(calc, *target,
                projectile.target_hardpoint, projectile.offset));
            const auto next = turned(calc, Facing{projectile.yaw, projectile.pitch}, wanted, projectile.turn_rate);
            result.projectile.yaw = next.yaw;
            result.projectile.pitch = next.pitch;
            result.projectile.step = scaled(calc, direction(calc, next.yaw, next.pitch), speed);
            if (!calc.ok()) return core::Result<ProjectileStep>::failure(calc.error("missile steering"));
        }
    }
    if (path_point) {
        if (projectile.turn_rate.raw() > 0) {
            motion_detail::Calc calc;
            const auto next = turned(calc, Facing{projectile.yaw, projectile.pitch},
                facing_toward(calc, projectile.position, *path_point), projectile.turn_rate);
            result.projectile.yaw = next.yaw; result.projectile.pitch = next.pitch;
            if (!calc.ok()) return core::Result<ProjectileStep>::failure(calc.error("rocket facing"));
        }
        const auto& registry = world.projectile_defences;
        for (const auto slot : registry.candidates(*path_point, &scratch.defence_inspected)) {
            ++scratch.defence_candidates;
            const auto& source = registry.sources[slot];
            if (players_allied(world.relationships, projectile.owner, source.owner, world.table)
                || !(source.active_shield || source.passive_shield || source.sensor_jammed)
                || !within_range(*path_point, source.position, source.radius(), RangeMetric::spatial)
                || strictly_within_range(projectile.position, source.position, source.radius(), RangeMetric::spatial)) continue;
            // RFL-07: entry is inclusive at both ends; each source keeps registration order.
            // The current point is already chosen, while the new route serves later frames.
            RocketPathWork work;
            auto repathed = repath_rocket(result.projectile, source.position, projectile.step, &work, policy);
            if (!repathed) return terminal_refusal(repathed.error());
            note_estimate(work);
        }
    } else {
        const auto& registry = world.projectile_defences;
        for (const auto slot : registry.candidates(projectile.position, &scratch.defence_inspected)) {
            ++scratch.defence_candidates;
            const auto& source = registry.sources[slot];
            if (players_allied(world.relationships, projectile.owner, source.owner, world.table)
                || !(source.active_shield || source.passive_shield || source.sensor_jammed)
                || !strictly_within_range(projectile.position, source.adjusted_position,
                    source.radius(), RangeMetric::spatial)) continue;
            if (projectile.turn_rate.raw() == 0) break;
            motion_detail::Calc calc;
            auto away = math::Vec3{calc.sub(projectile.position.x, source.adjusted_position.x),
                calc.sub(projectile.position.y, source.adjusted_position.y), calc.sub(projectile.position.z, source.adjusted_position.z)};
            if (away == math::Vec3{}) away.x = whole(1); // WPJ-17: exact coincidence is world +X
            const auto current = Facing{projectile.yaw, projectile.pitch};
            // WPJ-17: deflection replaces desired guidance before one independent yaw/pitch turn.
            const auto next = turned(calc, current, facing_toward(calc, {}, away), projectile.turn_rate);
            result.projectile.yaw = next.yaw; result.projectile.pitch = next.pitch;
            result.projectile.step = scaled(calc, direction(calc, next.yaw, next.pitch), speed);
            if (!calc.ok()) return core::Result<ProjectileStep>::failure(calc.error("projectile defence steering"));
            break;
        }
    }
    const auto& step = result.projectile.step;
    const auto& from = projectile.position;
    const math::Vec3 to = path_point.value_or(math::Vec3{q.take(math::add(from.x, step.x)),
        q.take(math::add(from.y, step.y)), q.take(math::add(from.z, step.z))});
    if (q.error) return core::Result<ProjectileStep>::failure(*q.error);

    if (world.projectile_collection == nullptr) {
        return core::Result<ProjectileStep>::failure(diagnostic(diagnostic_codes::worker_failure,
            "projectile collision requires its persistent collection"));
    }
    // DG-30: players ascend, but contacts within each player's persistent tree follow its ray
    // collection order. A nearer object or lower ID never displaces the first eligible contact.
    scratch.near.clear();
    for (const auto& player : world.relationships) {
        if (!world.hostile(projectile.owner, player.player_id)) continue;
        world.projectile_collection->ray_collect(player.player_id, from, to, scratch.contacts);
        scratch.candidate_count += scratch.contacts.size();
        for (const auto id : scratch.contacts) {
            const auto* unit = world.find(id);
            if (unit == nullptr || id == projectile.shooter || unit->profile == nullptr
                || !unit->profile->collision || !unit->profile->living_projectile_collision) continue;
            scratch.near.push_back(static_cast<std::uint32_t>(unit - world.units.data()));
        }
    }
    std::optional<Fixed> best;
    for (const auto position : scratch.near) {
        ++scratch.exact_count;
        const auto* unit = &world.units[position];
        const auto id = unit->id;
        const auto& profile = *unit->profile;
        std::optional<Fixed> entry;
        std::uint32_t mesh_hardpoint = no_hardpoint;
        if (profile.meshes.empty()) {
            auto box = segment_enters_box(*profile.collision, unit->transform, from, to);
            if (!box) return core::Result<ProjectileStep>::failure(box.error());
            entry = box.value();
        } else {
            // DG-36: the meshes, gated by the box around them. DG-38: the shield mesh only for a
            // shield-damaging projectile while the shield is up; a destroyed hardpoint's
            // attached model no longer collides.
            auto gate = segment_enters_box(*profile.mesh_bounds, unit->transform, from, to);
            if (!gate) return core::Result<ProjectileStep>::failure(gate.error());
            if (gate.value()) {
                const auto enabled = [&](const std::size_t index) {
                    const auto& mesh = profile.meshes[index];
                    if (mesh.shield) {
                        return projectile.shield_damage && unit->durability != nullptr
                            && unit->durability->shields.raw() > 0 && (world.damage == nullptr
                                || (!shield_depleted(*world.damage, *unit->durability, world.frame)
                                    && !in_ion_storm(*world.damage, *unit->durability, world.frame)));
                    }
                    const auto source = mesh.source_hardpoint;
                    if (source == no_hardpoint || unit->durability == nullptr || unit->durability_profile == nullptr
                        || source >= unit->durability_profile->hardpoints.size()
                        || source >= unit->durability->hardpoints.size()) {
                        return true;
                    }
                    return !(unit->durability_profile->hardpoints[source].max_health.raw() > 0
                             && unit->durability->hardpoints[source].raw() <= 0);
                };
                auto meshes = segment_hits_meshes(profile.meshes, enabled, unit->transform, from, to, mesh_work);
                if (!meshes) return core::Result<ProjectileStep>::failure(meshes.error());
                if (meshes.value()) {
                    entry = meshes.value()->fraction;
                    mesh_hardpoint = profile.meshes[meshes.value()->mesh].hardpoint;
                }
            }
        }
        // DG-37: a small craft is also hit, at the step's start, when the step meets its world box
        // and starts, ends or has its midpoint within its sphere.
        if (!entry && profile.sphere_modifier) {
            const auto placed = world_box(q, *profile.collision, unit->transform);
            if (q.error) return core::Result<ProjectileStep>::failure(*q.error);
            auto met = segment_enters_box(placed.box, placed_at_origin, from, to);
            if (!met) return core::Result<ProjectileStep>::failure(met.error());
            if (met.value()) {
                const auto radius = q.take(math::multiply(placed.largest_half, *profile.sphere_modifier));
                if (q.error) return core::Result<ProjectileStep>::failure(*q.error);
                if (within_sphere(unit->position, radius, from, to)) {
                    entry = Fixed{};
                    mesh_hardpoint = no_hardpoint;
                }
            }
        }
        // #669 (DG-39): a shot that reaches the unit it was fired at, aimed at one of its
        // hardpoints, damages the hardpoint that aim names, whichever mesh it met.
        if (entry && !profile.meshes.empty() && id == projectile.target && projectile.target_hardpoint != no_hardpoint
            && projectile.target_hardpoint < profile.aimed_routes.size()) {
            mesh_hardpoint = profile.aimed_routes[projectile.target_hardpoint];
        }
        if (entry) {
            best = entry;
            result.hit = id;
            result.mesh_hardpoint = mesh_hardpoint;
            result.meshed = !profile.meshes.empty();
            break;
        }
    }
    // LBS-05: a raised dome of a hostile base shield stops a shield-damaging projectile, and an upgraded one every
    // projectile. The nearer of the dome crossing and the contact above is the hit (LR-DOME-ORDER).
    for (const auto& dome : world.domes) {
        const auto* unit = &world.units[dome.unit];
        if (unit->id == projectile.shooter || !world.hostile(projectile.owner, unit->owner)
            || (!projectile.shield_damage && !dome.upgraded)) continue;
        const auto& profile = *unit->profile;
        auto gate = segment_enters_box(*profile.dome_bounds, unit->transform, from, to);
        if (!gate) return core::Result<ProjectileStep>::failure(gate.error());
        if (!gate.value()) continue;
        auto met = segment_hits_meshes(std::span<const CollisionMesh>(&*profile.dome, 1),
            [](std::size_t) { return true; }, unit->transform, from, to, mesh_work);
        if (!met) return core::Result<ProjectileStep>::failure(met.error());
        if (!met.value() || (best && *best <= met.value()->fraction)) continue;
        best = met.value()->fraction;
        result.hit = unit->id;
        result.mesh_hardpoint = no_hardpoint;
        result.meshed = true;
        result.dome = true;
    }
    if (best) {
        result.contact = math::Vec3{q.take(math::add(from.x, q.take(math::multiply(step.x, *best)))),
            q.take(math::add(from.y, q.take(math::multiply(step.y, *best)))),
            q.take(math::add(from.z, q.take(math::multiply(step.z, *best))))};
    }
    // DG-33: it moves on and counts its travel; without a hit it ends at its maximum travel.
    result.projectile.position = to;
    result.projectile.travelled = q.take(math::add(projectile.travelled, speed));
    bool terminal = result.projectile.travelled >= projectile.max_travel;
    auto reason = terminal ? ProjectileExpiryReason::travel_limit : ProjectileExpiryReason::none;
    if (result.projectile.flight) {
        const auto& flight = *result.projectile.flight;
        // WPJ-33: a grenade with a lifetime ends by that alone.
        const bool by_travel = projectile.max_travel.raw() > 0
            && !(flight.profile.kind == FlightKind::grenade && flight.profile.lifetime && flight.profile.lifetime->raw() > 0);
        terminal = by_travel
            ? result.projectile.travelled >= projectile.max_travel
            : flight.profile.lifetime && flight.age_frames
                > static_cast<std::uint64_t>(flight.profile.lifetime->raw() * 30 / Fixed::scale);
        reason = terminal ? (by_travel ? ProjectileExpiryReason::travel_limit
            : ProjectileExpiryReason::lifetime) : ProjectileExpiryReason::none;
        if (flight.profile.target_radius) {
            if (is_rocket(flight.profile.kind)) {
                const auto allowance = flight.shield_redirected ? flight.shield_allowance : flight.profile.authored_distance;
                if (!terminal && flight.path_distance >= allowance) {
                    terminal = true;
                    reason = ProjectileExpiryReason::target_radius;
                }
            } else if (flight.profile.kind == FlightKind::default_projectile) {
                // RFL-08: exact squared spatial displacement; equality does not expire.
                namespace wide = math::detail;
                const auto squared = [&](const math::Vec3& point) {
                    wide::UInt192 total{};
                    for (const auto& [a, b] : {std::pair{point.x, flight.origin.x},
                         std::pair{point.y, flight.origin.y}, std::pair{point.z, flight.origin.z}}) {
                        const auto magnitude = wide::unsigned_magnitude(a.raw() - b.raw());
                        static_cast<void>(wide::add_magnitude(total, wide::multiply_u64(magnitude, magnitude)));
                    }
                    return total;
                };
                if (!terminal && wide::compare(squared(to), squared(flight.aim)) > 0) {
                    terminal = true;
                    reason = ProjectileExpiryReason::target_radius;
                }
            }
        }
    }
    result.expired = !result.hit && terminal;
    if (result.expired) result.expiry_reason = reason;
    if (q.error) return core::Result<ProjectileStep>::failure(*q.error);
    return core::Result<ProjectileStep>::success(std::move(result));
}

core::Result<bool> heads_for_target(const CombatWorld& world, const ProjectileStep& flight) {
    const auto* target = world.find(flight.projectile.target);
    if (target == nullptr) return core::Result<bool>::success(false);
    motion_detail::Calc calc;
    const auto aim = homing_point(calc, *target, flight.projectile.target_hardpoint, {});
    if (!calc.ok()) return core::Result<bool>::failure(calc.error("projectile target direction"));
    const auto same_sign = [](const Fixed from, const Fixed to, const Fixed step) {
        return (to > from) == (step.raw() > 0) && (to < from) == (step.raw() < 0);
    };
    const auto& step = flight.projectile.step;
    return core::Result<bool>::success(same_sign(flight.from.x, aim.x, step.x) && same_sign(flight.from.y, aim.y, step.y)
        && same_sign(flight.from.z, aim.z, step.z));
}

void append_projectile(std::vector<std::uint8_t>& bytes, const Projectile& projectile) {
    const bool retained_profile = projectile.profile_key && (projectile.reflected
        || projectile.profile_key->kind != ProjectileProfileKind::ordinary);
    sim::detail::append_u64(bytes, projectile.id);
    sim::detail::append_u64(bytes, projectile.shooter);
    sim::detail::append_u64(bytes, projectile.target);
    sim::detail::append_u32(bytes, projectile.owner);
    sim::detail::append_u32(bytes, projectile.weapon);
    sim::detail::append_u32(bytes, projectile.target_hardpoint);
    sim::detail::append_u32(bytes, projectile.damage_type);
    // Bits 2 and 3 are the DG-05 gates' negation, so the M2 default (both gates true) keeps this
    // word's value exactly as before #440; bits 4 and 5 mark a homing projectile (#361); bits 6
    // and 7 an energy-damage and an ion-stun projectile (#561), so no earlier projectile changes.
    sim::detail::append_u32(bytes, (projectile.shield_damage ? 1U : 0U) | (projectile.hitpoint_damage ? 2U : 0U)
            | (projectile.allow_diminishing_firepower ? 0U : 4U) | (projectile.internal_damage_misc ? 0U : 8U)
            | (projectile.homing ? 16U : 0U) | (projectile.locked ? 32U : 0U) | (projectile.energy_damage ? 64U : 0U)
            | (projectile.ion_stun ? 128U : 0U) | (projectile.blast.enabled() ? 256U : 0U)
            | (projectile.explosion_requested ? 512U : 0U) | (projectile.flight ? 1024U : 0U)
            | (projectile.muzzle_delay_until != 0 ? 2048U : 0U)
            | (projectile.disable_engines_frames ? 4096U : 0U)
            | (projectile.damage_delay.raw() > 0 ? 8192U : 0U)
            | (!projectile.homing && projectile.turn_rate.raw() != 0 ? 16384U : 0U)
            | (projectile.flight && projectile.flight->shield_redirected ? 32768U : 0U)
            | (retained_profile ? 65536U : 0U) // reserved bit16, WRB-10
            | (projectile.damages_random_hardpoints ? 131072U : 0U) // bit17, WAD-27
            | (projectile.combat_mod.enabled ? 262144U : 0U) // bit18: a combat modifier follows the damage delay
            | (projectile.acceleration.raw() != 0 ? 524288U : 0U)); // bit19: WPJ-08, follows the combat modifier
    sim::detail::append_u32(bytes, 0);
    for (const auto& point : {projectile.position, projectile.step}) {
        sim::detail::append_i64(bytes, point.x.raw());
        sim::detail::append_i64(bytes, point.y.raw());
        sim::detail::append_i64(bytes, point.z.raw());
    }
    for (const auto value : {projectile.speed, projectile.travelled, projectile.max_travel, projectile.damage}) {
        sim::detail::append_i64(bytes, value.raw());
    }
    // A homing projectile (#361) appends its turn rate, facing and target-frame offset.
    if (projectile.homing) {
        for (const auto value : {projectile.turn_rate, projectile.yaw, projectile.pitch, projectile.offset.x,
                 projectile.offset.y, projectile.offset.z}) {
            sim::detail::append_i64(bytes, value.raw());
        }
    }
    // An ion-stun projectile (#561) appends its stun.
    if (projectile.ion_stun) {
        sim::detail::append_u32(bytes, projectile.ion_stun->frames);
        sim::detail::append_i64(bytes, projectile.ion_stun->speed_reduction.raw());
        sim::detail::append_i64(bytes, projectile.ion_stun->rate_reduction.raw());
        sim::detail::append_u32(bytes, projectile.ion_stun->stack ? 1U : 0U);
        if (projectile.ion_stun->radius.raw() > 0) sim::detail::append_i64(bytes, projectile.ion_stun->radius.raw()); // IS-08; zero keeps stock hashes
    }
    if (projectile.disable_engines_frames) sim::detail::append_u32(bytes, *projectile.disable_engines_frames);
    if (projectile.blast.enabled()) {
        const auto& blast = projectile.blast;
        for (const auto value : {blast.damage, blast.radius, blast.max_delay}) sim::detail::append_i64(bytes, value.raw());
        sim::detail::append_u32(bytes, blast.dropoff ? 1U : 0U);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(blast.tiers));
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(blast.max_victims));
        sim::detail::append_u32(bytes, blast.immune_faction ? 1U : 0U);
        sim::detail::append_u64(bytes, blast.immune_faction.value_or(0));
        sim::detail::append_i64(bytes, projectile.source_damage_factor.raw());
    }
    if (projectile.flight) {
        const auto& flight = *projectile.flight;
        const auto& profile = flight.profile;
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(profile.kind));
        sim::detail::append_u32(bytes, profile.target_radius ? 1U : 0U);
        sim::detail::append_u32(bytes, profile.lifetime ? 1U : 0U);
        if (profile.lifetime) sim::detail::append_i64(bytes, profile.lifetime->raw());
        for (const auto value : {profile.authored_distance, profile.curve_distance, profile.curve_offset, profile.straight_distance}) {
            sim::detail::append_i64(bytes, value.raw());
        }
        for (const auto& point : {flight.origin, flight.aim}) {
            sim::detail::append_i64(bytes, point.x.raw()); sim::detail::append_i64(bytes, point.y.raw());
            sim::detail::append_i64(bytes, point.z.raw());
        }
        sim::detail::append_u64(bytes, flight.age_frames);
        sim::detail::append_i64(bytes, flight.path_distance.raw());
        sim::detail::append_u32(bytes, flight.path_initialized ? 1U : 0U);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(flight.path.size()));
        for (const auto& segment : flight.path) {
            for (const auto& coefficient : {segment.a, segment.b, segment.c, segment.d}) {
                sim::detail::append_i64(bytes, coefficient.x.raw()); sim::detail::append_i64(bytes, coefficient.y.raw());
                sim::detail::append_i64(bytes, coefficient.z.raw());
            }
            sim::detail::append_i64(bytes, segment.length.raw());
        }
    }
    if (projectile.muzzle_delay_until != 0) sim::detail::append_u64(bytes, projectile.muzzle_delay_until);
    if (projectile.damage_delay.raw() > 0) sim::detail::append_i64(bytes, projectile.damage_delay.raw());
    if (projectile.combat_mod.enabled) {
        const auto& mod = projectile.combat_mod;
        sim::detail::append_u32(bytes, mod.stat); sim::detail::append_i64(bytes, mod.value.raw());
        sim::detail::append_u32(bytes, mod.duration_frames); sim::detail::append_u64(bytes, mod.categories);
        sim::detail::append_u32(bytes, mod.key);
    }
    if (projectile.acceleration.raw() != 0) sim::detail::append_i64(bytes, projectile.acceleration.raw());
    if (!projectile.homing && projectile.turn_rate.raw() != 0) {
        for (const auto value : {projectile.turn_rate, projectile.yaw, projectile.pitch}) sim::detail::append_i64(bytes, value.raw());
    }
    if (projectile.flight && projectile.flight->shield_redirected) {
        sim::detail::append_i64(bytes, projectile.flight->shield_allowance.raw());
    }
    if (retained_profile) {
        sim::detail::append_u64(bytes, projectile.profile_key->type);
        sim::detail::append_u32(bytes, projectile.profile_key->weapon);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(projectile.profile_key->kind));
        if (projectile.profile_key->kind == ProjectileProfileKind::lucky_shot)
            sim::detail::append_u64(bytes, projectile.profile_key->holder);
    }
}

} // namespace eawr::sim::tactical::detail
