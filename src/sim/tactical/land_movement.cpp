#include "land_phase_internal.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/land_formation.hpp"
#include "eawr/sim/tactical/land_deployment.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <limits>
#include <numeric>
#include <span>
#include <string>

namespace eawr::sim::tactical {
namespace {
// Logging-only sink (see LandMoveTrace); written by the platform at start-up, read by the ordered commit and install_path.
std::atomic<LandMoveTraceSink> g_trace_sink{nullptr};
void emit_trace(const LandMoveTrace& event) {
    if (const auto sink = g_trace_sink.load(std::memory_order_acquire)) sink(event);
}
using math::Fixed;
using math::Vec2;
constexpr auto zero = Fixed{};
constexpr auto one = Fixed::from_raw(Fixed::scale);
constexpr auto ten = Fixed::from_raw(10 * Fixed::scale);
constexpr auto land_straggler_near_hold_divisor = 100; // WLPA-93: one percent of maximum speed
constexpr std::uint32_t land_reorder_lookahead_ticks = 30;
struct Arithmetic {
    bool valid{true};
    Fixed add(Fixed a, Fixed b) { Fixed r; valid &= math::try_add(a, b, r); return r; }
    Fixed sub(Fixed a, Fixed b) { Fixed r; valid &= math::try_subtract(a, b, r); return r; }
    Fixed mul(Fixed a, Fixed b) { Fixed r; valid &= math::try_multiply(a, b, r); return r; }
    Fixed div(Fixed a, Fixed b) { Fixed r; valid &= math::try_divide(a, b, r); return r; }
    Vec2 sub(Vec2 a, Vec2 b) { return {sub(a.x, b.x), sub(a.y, b.y)}; }
    Vec2 add(Vec2 a, Vec2 b) { return {add(a.x, b.x), add(a.y, b.y)}; }
    Vec2 mul(Vec2 a, Fixed b) { return {mul(a.x, b), mul(a.y, b)}; }
    Fixed length(Vec2 a) { Fixed r; valid &= math::try_length(a, r); return r; }
};
Fixed absolute(Fixed value) {
    return Fixed::from_raw(value.raw() == std::numeric_limits<std::int64_t>::min()
        ? std::numeric_limits<std::int64_t>::max() : value.raw() < 0 ? -value.raw() : value.raw());
}
Vec2 forward(Fixed facing) { const auto v = math::sin_cos_turn(facing); return {v.cosine, v.sine}; }
// #11841. World positions in the four braking traces retain 24 significant
// binary digits. Round to nearest, ties to even, without leaving fixed point.
Fixed walker_coordinate(Fixed value) {
    const auto raw = value.raw();
    const auto magnitude = raw < 0 ? 0U - static_cast<std::uint64_t>(raw) : static_cast<std::uint64_t>(raw);
    const auto bits = std::bit_width(magnitude);
    if (bits <= 24) return value;
    const auto step = std::uint64_t{1} << (bits - 24);
    const auto low = magnitude & (step - 1);
    auto rounded = magnitude - low;
    if (low > step / 2 || (low == step / 2 && (rounded & step))) rounded += step;
    if (rounded > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return value;
    const auto result = static_cast<std::int64_t>(rounded);
    return Fixed::from_raw(raw < 0 ? -result : result);
}
bool needs_hull_pivot(const LandMovingMember& member, Fixed heading) {
    const auto& profile = member.profile;
    return profile.secondary_angle > zero && profile.secondary_max == zero
        && profile.secondary_in_place > zero && member.secondary_facing != heading;
}
// A stationary turn waits for exact alignment. Step duration is positive, but
// either rate * duration or the subsequent coefficient product can round to zero.
Fixed pivot_budget(Fixed rounded, Fixed rate, Fixed coefficient = one) {
    return rounded == zero && rate > zero && coefficient > zero ? Fixed::from_raw(1) : rounded;
}
Vec2 side(Vec2 f) { return {Fixed::from_raw(-f.y.raw()), f.x}; }
Fixed dot(Arithmetic& a, Vec2 x, Vec2 y) { return a.add(a.mul(x.x, y.x), a.mul(x.y, y.y)); }
Fixed approach(Arithmetic& a, Fixed speed, Fixed desired, const LandLocomotionProfile& p, Fixed dt) {
    if (speed < desired) return std::min(desired, a.add(speed, a.mul(p.acceleration, dt)));
    return std::max(desired, a.sub(speed, a.mul(p.deceleration, dt)));
}
// WLPA-90/91: the retail corner and approach rules (see docs/behaviour/walks/land-pathing.md). A turn is 2 pi radians; the
// deviation clamp is the retail one (20 to 100 world units); a sine or (1 - cosine) below the resolution is a straight
// continuation (it would divide by zero).
constexpr auto land_turn_radians = Fixed::from_raw(105414357);
constexpr auto land_double = Fixed::from_raw(2 * Fixed::scale);
constexpr auto land_corner_deviation_low = Fixed::from_raw(20 * Fixed::scale);
constexpr auto land_corner_deviation_high = Fixed::from_raw(100 * Fixed::scale);
constexpr auto land_corner_resolution = Fixed::from_raw(16);
constexpr auto land_unlimited = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
// A heading vector (unit) of the nearest earlier segment of `nodes` that has length, else the start heading; then the
// corner fraction onto the segment that leaves `index`. A path end has no corner.
Fixed path_corner_fraction(std::span<const Vec2> nodes, std::size_t index, Fixed start_heading, const LandTurnLimits& limits);
// The speed from which a body brakes at `deceleration` to `end_speed` within `distance`: sqrt(end^2 + 2 a d).
Fixed braking_speed(Fixed end_speed, Fixed deceleration, Fixed distance) {
    Arithmetic a;
    const auto squared = a.add(a.mul(end_speed, end_speed), a.mul(a.mul(land_double, deceleration), distance));
    Fixed result;
    if (!a.valid || !math::try_sqrt(squared, result)) return land_unlimited;
    return result;
}
// The braking speed, but never one whose step in `seconds` rounds to zero: a body a few raw units from its target arrives in
// that step instead of stopping short (a tiny authored deceleration would otherwise freeze it).
Fixed brake_cap(Fixed end_speed, Fixed deceleration, Fixed distance, Fixed seconds, Fixed top) {
    auto cap = braking_speed(end_speed, deceleration, distance);
    Arithmetic a;
    if (a.mul(cap, seconds) <= zero) cap = std::min(top, a.div(distance, seconds));
    return a.valid ? cap : land_unlimited;
}
// Correct lateral error relative to a fixed line, including on the last
// sample before replacing a moving walker's route.
std::optional<Fixed> walking_heading(Arithmetic& a, Vec2 start, Vec2 goal, Vec2 position,
    const LandFormationSettings* lane) {
    if (!lane || !lane->speed_authored || lane->maximum_side_error <= zero) return std::nullopt;
    const auto leg = a.sub(goal, start);
    const auto course = math::atan2_turn(leg.y, leg.x);
    if (!course) return std::nullopt;
    const auto axis = forward(course.value());
    const auto lateral = side(axis);
    const auto error = dot(a, a.sub(goal, position), lateral);
    const auto excess = a.sub(absolute(error), lane->minimum_side_error);
    if (excess <= zero) return course.value();
    const auto shift = a.div(error < zero ? a.sub(zero, excess) : excess, lane->maximum_side_error);
    const auto direction = a.add(axis, a.mul(lateral, shift));
    const auto corrected = math::atan2_turn(direction.y, direction.x);
    if (!corrected) return std::nullopt;
    return corrected.value();
}
// LR13-24. A walker follows its facing and can cross the end of the leg
// several units to one side. Measure the travel to the perpendicular through
// the goal. While walking away there is no forward crossing to brake for.
Fixed walker_approach_distance(Vec2 leg, Vec2 to_goal, Fixed facing) {
    Arithmetic a;
    const auto along = dot(a, leg, to_goal);
    const auto advance = dot(a, leg, forward(facing));
    if (!a.valid) return land_unlimited;
    if (along <= zero) return zero;
    Fixed distance;
    return advance > zero && math::try_divide(along, advance, distance) ? distance : land_unlimited;
}
// The distance `speed` needs to brake to a stop at `deceleration`.
Fixed stopping_distance(Fixed speed, Fixed deceleration) {
    Arithmetic a;
    if (deceleration <= zero) return land_unlimited;
    const auto distance = a.div(a.mul(speed, speed), a.mul(land_double, deceleration));
    return a.valid ? distance : land_unlimited;
}
// Path length from `from` through nodes[index..], stopping once it exceeds `horizon` (past it nothing slows the body).
Fixed path_length_ahead(std::span<const Vec2> nodes, Vec2 from, std::size_t index, Fixed horizon) {
    Arithmetic a;
    Fixed total;
    auto at = from;
    for (auto n = index; n < nodes.size() && total <= horizon; ++n) {
        total = a.add(total, a.length(a.sub(nodes[n], at)));
        at = nodes[n];
    }
    return a.valid ? total : land_unlimited;
}
Fixed path_corner_fraction(std::span<const Vec2> nodes, std::size_t index, Fixed start_heading, const LandTurnLimits& limits) {
    if (!limits.turns || index + 1 >= nodes.size()) return one;
    Arithmetic a;
    auto heading = forward(start_heading);
    auto earlier = index;
    while (earlier > 0 && nodes[earlier - 1] == nodes[index]) --earlier;
    if (earlier > 0) {
        const auto before = a.sub(nodes[index], nodes[earlier - 1]);
        const auto length = a.length(before);
        if (a.valid && length > zero) heading = {a.div(before.x, length), a.div(before.y, length)};
    }
    const auto leaving = a.sub(nodes[index + 1], nodes[index]);
    if (!a.valid) return one;
    return land_corner_fraction(heading, leaving, limits);
}
// LR13-17: the start gate of a Walk_Transition member is open when the published gate says so, or (the adapter read its
// MOVESTART clip) when it has waited the clip's whole logical frames. The debug build shows that the active
// frame is at least the frame count minus 2 minus the animation's playback-rate multiplier (frames of the clip, which is one
// frame of playback whatever the rate); the adapter has already taken that off the wait. A member with no clip has nothing to wait for.
bool start_gate_open(const LandMovingMember& m) {
    if (m.gates.start_almost_finished) return true;
    const auto& p = m.profile;
    if (!p.start_clock) return false;
    return m.transition_frame.raw() >= static_cast<std::int64_t>(p.start_clip_ticks) * Fixed::scale;
}
// LR13-17/24. The walker runs its physical step while MOVESTART is active.
// An externally gated profile has no clip clock to drive that transition.
bool accelerates_during_start(const LandMovingMember& m) {
    return m.profile.walk_transition && m.profile.start_clock && core::iequals(m.source.locomotor, "WALK_LOCOMOTOR");
}
// LR13-09/17/24. A forward step has no yaw at zero speed. Only the
// opening and closing strides scale the moving turn rate by velocity.
Fixed walker_yaw_budget(Arithmetic& a, Fixed budget, Fixed speed, const LandMovingMember& m, bool ending) {
    const auto limit = m.speed_limit();
    if (speed <= zero || limit <= zero) return zero;
    // The start gate hands off to MOVE before this tick's physical step.
    const bool starting = (m.state == LandWalkState::stopped || m.state == LandWalkState::starting)
        && m.profile.walk_transition && !start_gate_open(m);
    return starting || ending ? a.mul(budget, a.div(std::min(speed, limit), limit)) : budget;
}
// LR13-18. Admission and clip selection use the same whole-frame regions.
struct StopRegion {
    std::uint8_t variant;
    Fixed offset;
};
StopRegion stop_region(const LandMovingMember& m) {
    // An interrupted start has no MOVE footfall to wait for.
    if (m.state == LandWalkState::starting) return {1, zero};
    const auto& w = m.walker;
    std::uint8_t count = 1;
    while (count + 1U < w.frames.size() && w.frames[count + 1U]) ++count;
    const auto length = Fixed::from_integer(std::max(1U, w.frames[0] / count)).value().raw();
    return {static_cast<std::uint8_t>(1 + (w.cursor.raw() / length) % count),
        Fixed::from_raw(w.cursor.raw() % length)};
}
bool at_stop_region(const LandMovingMember& m) {
    // The active playback rate includes the turn fraction on the last MOVE.
    return stop_region(m).offset <= m.walker.move_step;
}
// LR13-18: the last complete stop sample plants the foot. The remaining
// fraction of a clip frame must not cause another short translation.
bool planted_stop(Arithmetic& a, const LandMovingMember& m) {
    const auto& w = m.walker;
    if (!w.variant || !w.pivot_ticks[0]) return false;
    const auto end = Fixed::from_integer(w.frames[w.variant]).value();
    return a.add(w.cursor, w.steps[w.variant]) >= a.sub(end, one);
}
// LC-31: a free body leaves its stop clip for the first turn pose. A held one keeps its state, so
// the clip runs on. The turn waits for its end: a foot cannot plant and step at the same time.
bool held_in_stop_clip(const LandMovingMember& body) {
    return body.walker.variant && body.gates.animation_prevents_movement;
}
bool point_stride(const LandMovingMember& body) {
    return body.speed > zero && body.speed_limit() > zero && body.walker.frames[1] && body.walker.pivot_ticks[0]
        && body.profile.deceleration > zero && !body.gates.animation_prevents_movement
        && (body.state == LandWalkState::moving || body.state == LandWalkState::stopping);
}
// LR13-18/25, WLAB-35. The walker's stop clip sets both the playback
// rate and the speed to shed. Neither factor falls below three quarters.
Fixed walker_deceleration(Arithmetic& a, const LandMovingMember& body, Fixed entry) {
    const auto fraction = std::clamp(a.div(entry, body.speed_limit()), Fixed::from_raw(3 * Fixed::scale / 4), one);
    return a.mul(body.profile.deceleration, a.mul(fraction, fraction));
}
// LR13-18/25. The first brake sample saves its incoming speed. Keep using
// that reference on both sides of the goal, even after the tracker ends.
Fixed walker_stop_rate(Arithmetic& a, const LandMovingMember& body) {
    if (body.speed_limit() <= zero) return body.profile.deceleration;
    return walker_deceleration(a, body, body.walker.variant && body.stop_velocity > zero ? body.stop_velocity : body.speed);
}
// WLAB-35, LR13-18/25. Dropping the path costs one deceleration sample.
// MOVE then holds that speed to the next footfall. The end clip brakes
// from its entry speed: both the speed and playback factors in the
// full-speed decrement scale by the retained fraction (Naboo, #12315).
Fixed point_stride_speed(Arithmetic& a, const LandMovingMember& body, Fixed seconds, bool admission, bool braking) {
    if (planted_stop(a, body)) return zero;
    if (!braking) return admission ? approach(a, body.speed, zero, body.profile, seconds) : body.speed;
    const auto entry = body.walker.variant ? body.stop_velocity : body.speed;
    const auto fraction = a.div(std::clamp(entry, zero, body.speed_limit()), body.speed_limit());
    const auto decrement = a.mul(a.mul(body.profile.deceleration, seconds), a.mul(fraction, fraction));
    return a.sub(body.speed, std::min(body.speed, decrement));
}
Vec2 walker_step(Arithmetic& a, Vec2 position, Vec2 delta, Fixed length, const LandWalkerMotion& walker, bool brake) {
    if (brake) {
        const auto previous = walker.prior_step;
        const auto distance = a.length(previous);
        if (distance > zero && dot(a, previous, delta) > zero)
            delta = a.mul(previous, a.div(length, distance));
    }
    const auto point = a.add(position, delta);
    return {walker_coordinate(point.x), walker_coordinate(point.y)};
}
// A turn is a sequence of committed steps. Replacing the order may shorten
// the arc, but cannot reverse a planted foot or skip the exit on that side.
constexpr std::uint8_t pivot_side_count = 5;
bool pivot_available(const LandWalkerMotion& w, bool left) {
    const auto base = left ? 0U : pivot_side_count;
    return w.pivot_rate > zero && w.pivot_ticks[base] && w.pivot_ticks[base + 1U] && w.pivot_ticks[base + 4U];
}
LandPivotStep pivot_step(Arithmetic& a, const LandWalkerMotion& w, Fixed yaw, Fixed deadband, Fixed budget) {
    auto step = w.pivot;
    const bool left = yaw > zero;
    const auto side = left ? 0U : pivot_side_count;
    const auto begin = static_cast<std::uint8_t>(side + 1U);
    if (!step.clip) return {begin, 0, {}};
    const auto duration = w.pivot_ticks[step.clip - 1U];
    const auto phase = (step.clip - 1U) % pivot_side_count;
    // An interrupted opening holds its last pose. A moving foot instead
    // carries the hold to the end of the exit, after planting.
    if (step.elapsed < duration) {
        ++step.elapsed;
        if (step.elapsed < duration || (step.exit_after_step && (phase == 0U || phase == 4U))) return step;
    }
    const auto angle = absolute(yaw);
    if (phase == 4U) {
        if (angle > deadband && pivot_available(w, left)) return {begin, 0, {}};
        return {};
    }
    const bool same_side = left == (step.clip <= pivot_side_count);
    if (step.exit_after_step || !same_side || angle <= deadband)
        return {static_cast<std::uint8_t>(step.clip <= pivot_side_count ? 5 : 10), 0, {},
            step.exit_after_step && phase != 0U};

    // The opening hands off one stopped-rate increment before selecting
    // the first step. Later steps use the residual at the clip boundary.
    const auto remaining = phase ? angle : a.sub(angle, std::min(angle, budget));
    const auto full = Fixed::from_ratio(1, 8).value();
    const auto half = Fixed::from_ratio(1, 16).value();
    auto size = remaining >= full ? 2U : remaining >= half ? 3U : 4U;
    if (!w.pivot_ticks[side + size - 1U]) size = 2U;
    const auto rate = size == 2U ? w.pivot_rate : size == 3U ? Fixed::from_raw(w.pivot_rate.raw() / 2)
        : a.mul(w.pivot_rate, a.div(remaining, full));
    return {static_cast<std::uint8_t>(side + size), 0, std::max(rate, Fixed::from_raw(1))};
}
bool valid_stride(const LandWalkerMotion& w) {
    if (w.turn_only && !w.pivot_ticks[0] && !w.pivot_ticks[pivot_side_count]) return false;
    if (w.pivot.clip > w.pivot_ticks.size() || w.pivot.rate < zero || w.pivot.rate > w.pivot_rate) return false;
    if (w.pivot.clip) {
        const auto i = w.pivot.clip - 1U;
        if (w.variant || !pivot_available(w, w.pivot.clip <= pivot_side_count)) return false;
        const auto phase = i % pivot_side_count;
        if (w.pivot.elapsed > w.pivot_ticks[i] || (w.pivot.elapsed == w.pivot_ticks[i] && !w.pivot.exit_after_step)
            || ((phase == 0U || phase == 4U) != (w.pivot.rate == zero))) return false;
        if (phase != 0U && phase != 4U && w.pivot.elapsed == w.pivot_ticks[i]) return false;
    } else if (w.pivot.elapsed || w.pivot.rate != zero || w.pivot.exit_after_step) return false;
    if (w.variant >= w.frames.size() || w.cursor < zero || w.pivot_rate < zero) return false;
    for (std::size_t i = 0; i < w.frames.size(); ++i) {
        if (w.steps[i] < zero || (w.frames[i] == 0) != (w.steps[i] == zero)) return false;
        if (i && w.frames[i] && !w.frames[i - 1]) return false;
    }
    if (!w.frames[1]) return w.variant == 0 && w.cursor == zero && w.move_step == zero;
    if (w.move_step < zero || w.move_step > w.steps[0]) return false;
    return w.frames[w.variant] && w.cursor <= Fixed::from_integer(w.frames[w.variant]).value();
}
bool valid_path(const LandMovingSquad& squad) {
    // A container that a contact pushed to an open spot walks its temporary route with no base path (WLPA-57).
    return squad.next_node <= squad.path.nodes.size()
        && ((squad.order != LandMoveOrder::following && squad.order != LandMoveOrder::recovering)
            || squad.temporary_first != 0
            || (squad.path.status == LandPathStatus::found && !squad.path.nodes.empty()));
}
// WLPA-82: a soft pair is two Infantry/Bike bodies.
bool soft_group(units::LandCollisionGroup group) { return land_soft_collision_class(group); }
bool moving_order(const LandMovingSquad& s) {
    return s.order == LandMoveOrder::following || s.order == LandMoveOrder::recovering || s.order == LandMoveOrder::yielded;
}
// A container that a contact pushed to an open spot has no base path: when its temporary route is cleared its move is
// complete (the rule `release` applies), or the state would be refused by from_checkpoint.
void settle_routeless(LandMovingSquad& s) {
    if (!s.generic_team && s.temporary_first == 0 && s.path.nodes.empty()
        && (s.order == LandMoveOrder::following || s.order == LandMoveOrder::recovering)) s.order = LandMoveOrder::reached;
}
// Drops a squad's detour completely: the route, and the tracker and the lock of each member. A tracker left on an empty
// route makes the state invalid (#12468), and a lock left on a body that is gone refuses every later detour (#12470).
// It scans the members because a removal calls it while the per-squad member index is out of date.
void drop_detour(LandMovement::Checkpoint& state, const std::size_t index) {
    auto& squad = state.squads[index];
    squad.temporary_path = {}; squad.temporary_next = 0; squad.temporary_first = 0; squad.temporary_second = 0;
    for (auto& member : state.members) if (member.squad == index) { member.temporary_next = 0; member.collision_lock = 0; }
    settle_routeless(squad);
}
} // namespace

namespace {
bool active(LandMoveOrder order) { return order == LandMoveOrder::following || order == LandMoveOrder::recovering; }
// WLPA-85: the members of a reached non-generic squad keep finishing passive slot recovery after the container's move ended.
bool follows(const LandMovingSquad& squad) {
    return active(squad.order) || (squad.order == LandMoveOrder::reached && !squad.generic_team);
}
}

Fixed land_corner_fraction(Vec2 heading, Vec2 segment, const LandTurnLimits& limits) {
    if (!limits.turns || limits.maximum_speed <= zero) return one;
    // A local checker: a corner outside the fixed-point range simply does not limit; it is never a simulation failure.
    Arithmetic a;
    const auto length = a.length(segment);
    if (!a.valid || length <= zero) return one;
    const Vec2 unit{a.div(segment.x, length), a.div(segment.y, length)};
    const auto cosine = std::clamp(dot(a, heading, unit), Fixed::from_raw(-Fixed::scale), one);
    const auto sine = absolute(a.sub(a.mul(heading.x, unit.y), a.mul(heading.y, unit.x)));
    const auto omega = a.mul(limits.turn_rate, land_turn_radians);
    auto speed = limits.maximum_speed;
    if (sine > land_corner_resolution) speed = std::min(speed, a.div(a.mul(omega, length), a.mul(sine, land_double)));
    const auto bend = a.sub(one, cosine);
    if (bend > land_corner_resolution) {
        auto half = a.div(length, land_double);
        // WLPA-90. With a positive minimum the departure calculation
        // shortens a long leg to the chord of the full-speed turn. Only
        // the deviation bound changes: the circle bound there is top speed.
        if (limits.walking && limits.minimum_fraction > zero && omega > zero)
            half = std::min(half, a.div(a.mul(limits.maximum_speed, sine), omega));
        const auto deviation = std::clamp(half, land_corner_deviation_low, land_corner_deviation_high);
        speed = std::min(speed, a.div(a.mul(deviation, omega), bend));
    }
    const auto fraction = a.div(speed, limits.maximum_speed);
    if (!a.valid) return one;
    if (fraction < limits.minimum_fraction) return zero;
    return std::clamp(fraction, zero, one);
}

// WLPA-91: a walker can start inside the effective type angle or one frame of yaw.
// Contact recovery has no path corner at which to apply a corner speed limit.
bool LandMovingMember::walker_needs_start_turn(Fixed heading_error, Fixed frame_turn) const noexcept {
    return absolute(heading_error) > std::max(profile.close_enough_angle, frame_turn)
        && core::iequals(source.locomotor, "WALK_LOCOMOTOR");
}

bool LandMovingMember::bind_speed_bonus(Fixed bonus, LandMovingSquad* parent, Fixed team_bonus,
    std::optional<Fixed> rush) noexcept {
    if (rush) {
        research_maximum = rush;
        if (parent) parent->research_maximum = rush;
        return true;
    }
    // LC-14 / WLPA-46: the ledger already reduced categories and applied the WHE-55 floor.
    const auto scaled = [](Fixed base, Fixed delta, std::optional<Fixed>& limit) {
        if (delta == zero) { limit.reset(); return true; }
        Fixed factor, result;
        if (!math::try_add(one, delta, factor) || factor < zero || !math::try_multiply(base, factor, result)) return false;
        limit = result;
        return true;
    };
    std::optional<Fixed> next;
    if (!scaled(profile.maximum_speed, bonus, next)) return false;
    if (parent) {
        // LC-82/83: a formation has its own modifier on the spawn cap. Generic members walk independently.
        // A direct object's command wrapper tracks the same physical member, even if both share a type.
        if (parent->generic_team) parent->research_maximum.reset();
        else if (!parent->has_formation) parent->research_maximum = next;
        else if (!scaled(parent->maximum_speed, team_bonus, parent->research_maximum)) return false;
    }
    research_maximum = next;
    return true;
}

bool LandMovement::set_speed_bonus(std::size_t index, Fixed bonus, Fixed team_bonus, std::optional<Fixed> rush) noexcept {
    if (index >= state_.members.size()) return false;
    auto& member = state_.members[index];
    auto* parent = squad_members_[member.squad].front() == index ? &state_.squads[member.squad] : nullptr;
    const auto previous = member.speed_limit();
    const auto previous_parent = parent ? parent->speed_limit() : zero;
    if (!member.bind_speed_bonus(bonus, parent, team_bonus, rush)) return false;
    // A withdrawn cap can leave an over-limit velocity at the save boundary. Keep the tracker and transition clocks.
    if (member.speed_limit() < previous) {
        member.speed = std::min(member.speed, member.speed_limit());
        if (parent && parent->generic_team) parent->speed = member.speed;
    }
    if (parent && parent->speed_limit() < previous_parent) parent->speed = std::min(parent->speed, parent->speed_limit());
    return true;
}

LandTurnLimits LandMovement::turn_limits(std::size_t index) const {
    const auto& s = state_.squads[index];
    LandTurnLimits limits;
    limits.maximum_speed = s.speed_limit();
    limits.turns = !s.generic_team && limits.maximum_speed > zero && !squad_members_[index].empty();
    if (limits.turns && !s.has_formation && single_body(index)) {
        const auto& body = state_.members[squad_members_[index].front()];
        limits.walking = body.profile.min_speed_fraction_for_turn > zero && body.walker.frames[1]
            && body.walker.pivot_rate > zero && accelerates_during_start(body);
    }
    bool first = true;
    for (const auto member : squad_members_[index]) {
        const auto& profile = state_.members[member].profile;
        if (profile.turn_rate <= zero) limits.turns = false;
        if (first || profile.turn_rate < limits.turn_rate) limits.turn_rate = profile.turn_rate;
        if (profile.deceleration > zero && (limits.deceleration == zero || profile.deceleration < limits.deceleration))
            limits.deceleration = profile.deceleration;
        limits.minimum_fraction = std::max(limits.minimum_fraction, profile.min_speed_fraction_for_turn);
        if (first || profile.close_enough_angle < limits.close_enough) limits.close_enough = profile.close_enough_angle;
        first = false;
    }
    if (limits.deceleration == zero) {
        // Retail: a team container with no authored deceleration brakes with its maximum speed per frame (a one-frame stop).
        Arithmetic a;
        limits.deceleration = a.mul(limits.maximum_speed, Fixed::from_raw(static_cast<std::int64_t>(logical_frames_per_second) * Fixed::scale));
        if (!a.valid) limits.turns = false;
    }
    return limits;
}

std::optional<std::vector<Vec2>> land_rows_layout(std::span<const LandRowsInput> members) {
    const auto count = members.size();
    std::vector<Vec2> slots(count);
    if (count == 0) return slots;
    Arithmetic a;
    const auto two = Fixed::from_raw(2 * Fixed::scale);
    std::vector<std::size_t> order(count);
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
        if (members[x].forward != members[y].forward) return members[x].forward > members[y].forward;
        return members[x].id < members[y].id;
    });
    std::size_t columns = 1;
    while (columns * columns < count) ++columns;
    Fixed row_x, previous_depth;
    for (std::size_t begin = 0, row = 0; begin < count; begin += columns, ++row) {
        const auto end = std::min(count, begin + columns);
        std::sort(order.begin() + static_cast<std::ptrdiff_t>(begin), order.begin() + static_cast<std::ptrdiff_t>(end),
            [&](std::size_t x, std::size_t y) {
                if (members[x].side != members[y].side) return members[x].side < members[y].side;
                return members[x].id < members[y].id;
            });
        Fixed width, depth;
        for (auto k = begin; k < end; ++k) {
            const auto& m = members[order[k]];
            width = a.add(width, a.add(a.mul(two, m.hard_y), m.gap));
            depth = std::max(depth, a.add(a.mul(two, m.hard_x), m.gap));
        }
        if (row > 0) row_x = a.sub(row_x, a.div(a.add(previous_depth, depth), two));
        auto cursor = a.sub(zero, a.div(width, two));
        for (auto k = begin; k < end; ++k) {
            const auto& m = members[order[k]];
            const auto cell = a.add(a.mul(two, m.hard_y), m.gap);
            slots[order[k]] = {row_x, a.add(cursor, a.div(cell, two))};
            cursor = a.add(cursor, cell);
        }
        previous_depth = depth;
    }
    if (!a.valid) return std::nullopt;
    return slots;
}

std::optional<std::vector<LandRolloutSlot>> land_rollout_layout(LandRowsInput first, std::size_t count,
    std::size_t team_size, bool container, Fixed pitch_scale) {
    // LR5-12: centre the default formation on the release ray. A short last rank
    // redistributes the extra space at both edges and between adjacent cells.
    Arithmetic a;
    const auto number = [](std::size_t n) { return Fixed::from_raw(static_cast<std::int64_t>(n) * Fixed::scale); };
    if (count == 0 || count > static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max() / Fixed::scale)
        || first.gap < zero) return std::nullopt;
    const auto half = Fixed::from_raw(Fixed::scale / 2);
    const Vec2 cell{a.add(a.mul(number(2), first.hard_x), first.gap), a.add(a.mul(number(2), first.hard_y), first.gap)};
    const auto ranks = [&](Vec2 size, std::size_t n, Vec2& box) -> std::optional<std::vector<Vec2>> {
        Fixed width;
        const auto area = a.mul(a.mul(size.x, size.y), number(n));
        const auto target = a.div(a.mul(area, number(9)), number(5));
        if (!a.valid || size.x <= zero || size.y <= zero || !math::try_sqrt(std::max(number(400), target), width))
            return std::nullopt;
        const auto columns = std::clamp(static_cast<std::size_t>(width.raw() / size.y.raw()), std::size_t{1}, n);
        const auto rows = 1 + (n - 1) / columns;
        box = {a.mul(size.x, number(rows)), width};
        std::vector<Vec2> result;
        result.reserve(n);
        for (std::size_t row = 0; row < rows; ++row) {
            const auto used = std::min(columns, n - result.size());
            const auto step = a.div(a.add(width, size.y), number(used + 1));
            const auto x = a.mul(size.x, a.sub(a.mul(number(rows - 1), half), number(row)));
            for (std::size_t col = 0; col < used; ++col)
                result.push_back({x, a.mul(step, a.sub(number(col), a.mul(number(used - 1), half)))});
        }
        if (!a.valid) return std::nullopt;
        return result;
    };
    Vec2 box;
    if (!team_size) {
        const auto single = ranks(cell, count, box);
        if (!single) return std::nullopt;
        std::vector<LandRolloutSlot> result(count);
        for (std::size_t i = 0; i < count; ++i) result[i] = {(*single)[i], (*single)[i], zero, (*single)[i]};
        return result;
    }
    team_size = std::min(team_size, count);
    // The full squad establishes the pitch even when the last unload is partial.
    std::optional<std::vector<Vec2>> inner;
    if (container) {
        std::vector<LandRowsInput> members(team_size, first);
        for (std::size_t i = 0; i < team_size; ++i) members[i].id = static_cast<EntityId>(i + 1);
        inner = land_rows_layout(members);
        if (!inner) return std::nullopt;
        const auto depth = a.sub(zero, inner->back().x);
        box = {a.add(depth, a.mul(number(2), first.hard_x)),
            a.mul(number(2), a.sub(first.hard_y, inner->front().y))};
        for (auto& offset : *inner) offset.x = a.add(offset.x, a.mul(depth, half));
    } else inner = ranks(cell, team_size, box);
    if (!inner || !a.valid) return std::nullopt;
    if (pitch_scale <= zero) return std::nullopt;
    const auto pitch = a.mul(box, a.mul(pitch_scale, half));
    auto centres = ranks(pitch, 1 + (count - 1) / team_size, box);
    if (!centres) return std::nullopt;
    std::vector<LandRolloutSlot> result(count);
    for (std::size_t squad = 0; squad < centres->size(); ++squad) {
        const auto centre = (*centres)[squad];
        // LC-80: a squad turns by the bearing from the drop point to its centre; a squad on the point keeps the axes.
        Fixed bearing{};
        if (centre.x != zero || centre.y != zero) {
            const auto angle = math::atan2_turn(centre.y, centre.x);
            if (!angle) return std::nullopt;
            bearing = angle.value();
        }
        const auto direction = math::sin_cos_turn(bearing);
        for (auto i = squad * team_size; i < std::min(count, (squad + 1) * team_size); ++i) {
            const auto offset = (*inner)[i % team_size];
            const Vec2 turned{a.sub(a.mul(offset.x, direction.cosine), a.mul(offset.y, direction.sine)),
                a.add(a.mul(offset.x, direction.sine), a.mul(offset.y, direction.cosine))};
            result[i] = {a.add(centre, turned), a.add(centre, offset), bearing, centre};
        }
    }
    if (!a.valid) return std::nullopt;
    return result;
}

Fixed land_member_desired_speed(Fixed parent, Fixed maximum, Fixed error, bool turning) noexcept {
    if (turning || maximum <= zero) return zero;
    Arithmetic a;
    parent = std::clamp(parent, zero, maximum);
    Fixed desired = parent;
    // LR3-15: inclusive one-unit deadband, lag / 10; overshoot uses its square.
    if (error > one) {
        const auto blend = std::clamp(a.div(error, ten), zero, one);
        desired = a.add(parent, a.mul(a.sub(maximum, parent), blend));
    } else if (error < Fixed::from_raw(-Fixed::scale)) {
        const auto blend = std::clamp(a.div(error, ten), Fixed::from_raw(-Fixed::scale), zero);
        desired = a.mul(parent, a.sub(one, a.mul(blend, blend)));
    }
    return a.valid ? std::clamp(desired, zero, maximum) : zero;
}

bool LandMovement::valid_pads(const std::span<const LandPadBody> pads) noexcept {
    for (std::size_t i = 0; i < pads.size(); ++i) {
        const auto& pad = pads[i];
        if (!pad.object || (i && pads[i - 1].object >= pad.object) || pad.half_x <= zero || pad.half_y <= zero
            || pad.group == units::LandCollisionGroup::none || pad.group > units::LandCollisionGroup::giant_vehicle) return false;
    }
    return true;
}

std::optional<LandMovement> LandMovement::from_checkpoint(Checkpoint saved, const std::span<const LandPadBody> pads) {
    LandMovement result;
    if (!valid_pads(pads)) return std::nullopt;
    std::vector<EntityId> ids;
    for (const auto& squad : saved.squads) {
        if (!squad.object || squad.jiggle < zero || squad.assigned_speed < zero || squad.collision_speed < zero
            || squad.collision_class > units::LandCollisionGroup::giant_vehicle
            || (squad.generic_team && squad.collision_class != units::LandCollisionGroup::none)
            || squad.maximum_speed < zero || squad.speed < zero || squad.rear_extent < zero
            || squad.formation_length < zero || squad.straggler_wait_remaining > land_straggler_wait_visits
            || squad.temporary_next > squad.temporary_path.nodes.size()
            || (squad.temporary_first && (squad.temporary_path.status != LandPathStatus::found
                || squad.temporary_path.nodes.size() < 2))
            || !valid_path(squad) || squad.order > LandMoveOrder::reached
            || (squad.order == LandMoveOrder::yielded && !squad.yielding_to)) return std::nullopt;
        ids.push_back(squad.object);
    }
    for (const auto& m : saved.members) {
        if (!m.object || m.squad >= saved.squads.size() || m.profile.maximum_speed < zero
            || m.profile.acceleration < zero || m.profile.deceleration < zero || m.profile.turn_rate < zero
            || m.profile.min_speed_fraction_for_turn < zero || m.profile.min_speed_fraction_for_turn > one
            || m.profile.close_enough_angle < zero
            || m.profile.secondary_angle < zero || m.profile.secondary_min < zero
            || m.profile.secondary_max < m.profile.secondary_min || m.profile.secondary_in_place < zero
            || (m.profile.secondary_angle == zero && m.secondary_facing != zero)
            || math::wrap_turn(m.secondary_facing) != m.secondary_facing
            || m.profile.radius < zero || m.speed < zero || m.speed > m.speed_limit()
            || m.strafe_leg > LandStrafeLeg::outbound || (m.strafe_leg != LandStrafeLeg::none && !m.flying())
            || m.strafe_length < zero || (m.strafe_leg == LandStrafeLeg::none && (m.strafe_height != zero || m.strafe_length != zero))
            || !valid_stride(m.walker)
            || m.transition_frame < zero || m.deployment_frame < zero || m.straggler_best_lag < Fixed::from_raw(-1)
            || m.assigned_speed < zero || m.collision_speed < zero
            || m.hard_x < zero || m.hard_y < zero || m.gap < zero
            || m.state > LandWalkState::undeploying) return std::nullopt;
        ids.push_back(m.object);
        const auto& s = saved.squads[m.squad];
        if (m.next_node > s.path.nodes.size() || m.temporary_next > s.temporary_path.nodes.size()) return std::nullopt;
    }
    std::sort(ids.begin(), ids.end());
    if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) return std::nullopt;
    for (const auto& pad : pads) if (std::binary_search(ids.begin(), ids.end(), pad.object)) return std::nullopt;
    if (saved.contact_settings.prediction_seconds < zero || saved.contact_settings.minimum_prediction_distance < zero)
        return std::nullopt;
    // WLPA-82: a contact names collision bodies: a formation squad with a class (its object id) or a generic-team member.
    // A formation squad without a class owns terrain contacts only (#6061).
    std::vector<EntityId> body_ids, terrain_ids;
    std::vector<const LandMovingMember*> first_member(saved.squads.size(), nullptr);
    for (const auto& m : saved.members) {
        if (saved.squads[m.squad].generic_team) body_ids.push_back(m.object);
        if (!first_member[m.squad]) first_member[m.squad] = &m;
    }
    for (std::size_t i = 0; i < saved.squads.size(); ++i) {
        const auto& squad = saved.squads[i];
        if (squad.generic_team || !first_member[i] || (!squad.has_formation && first_member[i]->flying())) continue;
        const auto group = squad.has_formation ? squad.collision_class : first_member[i]->profile.collision_class;
        if (group != units::LandCollisionGroup::none) body_ids.push_back(squad.object);
        else if (squad.has_formation) terrain_ids.push_back(squad.object);
    }
    for (const auto& pad : pads) body_ids.push_back(pad.object);
    std::sort(body_ids.begin(), body_ids.end());
    for (std::size_t i = 0; i < saved.contacts.size(); ++i) {
        const auto& c = saved.contacts[i];
        const auto body_exists = [&](EntityId id) { return std::binary_search(body_ids.begin(), body_ids.end(), id); };
        // LE-OCCUPY / FD-82: a pad that reached final lifetime since the last service may still be named by one endpoint of a
        // retained row; it is not a squad or member id, so it can only be a retired pad. The row resolves at the next service.
        // Deliberate: pads are not saved, so a retired pad cannot be told from any other unknown id. One unknown endpoint beside
        // a real body is accepted (the row resolves at the next service, harmless); a row with no body at either end is refused.
        const auto retired = [&](EntityId id) {
            return !body_exists(id) && !std::binary_search(ids.begin(), ids.end(), id);
        };
        const bool first_ok = body_exists(c.first)
            || (!c.second && std::find(terrain_ids.begin(), terrain_ids.end(), c.first) != terrain_ids.end())
            || (c.second && body_exists(c.second) && retired(c.first));
        const bool second_ok = !c.second || body_exists(c.second) || (body_exists(c.first) && retired(c.second));
        if (!first_ok || !second_ok || (c.second && c.second <= c.first)
            || ((c.kind == LandContactKind::terrain) != (c.second == 0))
            || c.kind > LandContactKind::moving_moving || c.state > LandContactState::fleeing
            || c.route > LandContactRoute::escape_opposed
            || (c.first_speed_limit && *c.first_speed_limit < zero)
            || (c.second_speed_limit && *c.second_speed_limit < zero)
            || c.search > LandContactSearch::installed || c.deadlock_remaining > 30 || c.search_passes > 2
            || c.retry_remaining > land_contact_retry_visits
            || (c.primary && c.primary != c.first && c.primary != c.second)
            || (c.route_actor && c.route_actor != c.first && c.route_actor != c.second)
            || (c.installed && (!c.route_actor || !c.search_succeeded || c.search != LandContactSearch::installed))
            || (c.recorded_member && c.recorded_member != c.first && c.recorded_member != c.second)
            || (c.restart_tick > 2 && c.restart_tick - 2 > saved.tick)) return std::nullopt;
        if (i && std::pair{saved.contacts[i - 1].first, saved.contacts[i - 1].second} >= std::pair{c.first, c.second})
            return std::nullopt;
    }
    for (const auto& s : saved.squads) if (s.temporary_first) {
        const auto contact = std::find_if(saved.contacts.begin(), saved.contacts.end(), [&](const auto& c) {
            return c.first == s.temporary_first && c.second == s.temporary_second;
        });
        if (contact == saved.contacts.end() || !contact->installed) return std::nullopt;
    }
    // The squad a body id acts for: a generic member's squad, or the container's own squad.
    const auto squad_of_body = [&](EntityId id) -> std::size_t {
        for (const auto& m : saved.members) if (m.object == id) return m.squad;
        for (std::size_t i = 0; i < saved.squads.size(); ++i) if (saved.squads[i].object == id) return i;
        return saved.squads.size();
    };
    for (const auto& c : saved.contacts) if (c.installed && c.state != LandContactState::resolved) {
        const auto index = squad_of_body(c.route_actor);
        if (index >= saved.squads.size()) return std::nullopt;
        const auto& s = saved.squads[index];
        if (s.temporary_first != c.first || s.temporary_second != c.second) return std::nullopt;
    }
    result.state_ = std::move(saved);
    result.pads_.assign(pads.begin(), pads.end());
    result.proposals_.resize(result.state_.members.size());
    result.member_motion_inputs_.resize(result.state_.members.size());
    result.staged_slot_.resize(result.state_.members.size());
    result.staged_straggler_lag_.resize(result.state_.members.size());
    result.member_visits_.resize(result.state_.members.size());
    result.squad_visits_.resize(result.state_.squads.size());
    result.squad_proposals_.resize(result.state_.squads.size());
    result.member_order_.resize(result.state_.members.size());
    result.squad_members_.resize(result.state_.squads.size());
    result.contact_order_.reserve(result.state_.contacts.size());
    result.contact_observations_.resize(result.state_.contacts.size());
    for (std::size_t i = 0; i < result.state_.members.size(); ++i)
        result.squad_members_[result.state_.members[i].squad].push_back(i);
    for (std::size_t i = 0; i < result.squad_members_.size(); ++i) if (result.state_.squads[i].generic_team) {
        auto& group = result.squad_members_[i];
        std::sort(group.begin(), group.end(), [&](auto x, auto y) {
            return result.state_.members[x].object < result.state_.members[y].object;
        });
    }
    for (std::size_t i = 0; i < result.state_.squads.size(); ++i)
        if (result.state_.squads[i].generic_team && result.squad_members_[i].empty()) return std::nullopt;
    std::iota(result.member_order_.begin(), result.member_order_.end(), std::size_t{});
    std::sort(result.member_order_.begin(), result.member_order_.end(), [&](auto x, auto y) {
        return result.state_.members[x].object < result.state_.members[y].object;
    });
    result.build_bodies();
    return result;
}


void LandMovement::build_bodies() {
    bodies_.clear();
    body_of_member_.assign(state_.members.size(), no_body);
    body_of_squad_.assign(state_.squads.size(), no_body);
    for (const auto i : member_order_) {
        const auto& m = state_.members[i];
        if (!state_.squads[m.squad].generic_team) continue;
        Body body;
        body.object = m.object; body.squad = m.squad; body.member = i; body.holder = i; body.generic = true;
        bodies_.push_back(body);
    }
    for (std::size_t i = 0; i < state_.squads.size(); ++i) {
        const auto& s = state_.squads[i];
        if (s.generic_team || squad_members_[i].empty()) continue;
        // LR6-18. The ground contact solver cannot issue a detour to an aircraft.
        if (!s.has_formation && state_.members[squad_members_[i].front()].flying()) continue;
        // WLPA-82: a formation team is a body by its container's class; a single object by its own.
        const auto group = s.has_formation ? s.collision_class : state_.members[squad_members_[i].front()].profile.collision_class;
        const bool classless = group == units::LandCollisionGroup::none;
        if (classless && !s.has_formation) continue;
        Body body;
        body.terrain_only = classless;
        body.object = s.object; body.squad = i; body.holder = squad_members_[i].front(); body.container = true;
        body.single = !s.has_formation;
        bodies_.push_back(body);
    }
    // LE-OCCUPY: a pad is a body of its own: no squad, no member, never moving.
    for (std::size_t i = 0; i < pads_.size(); ++i) {
        Body body;
        body.object = pads_[i].object; body.squad = no_body; body.member = no_body; body.holder = no_body;
        body.pad = true; body.pad_slot = i;
        bodies_.push_back(body);
    }
    std::sort(bodies_.begin(), bodies_.end(), [](const Body& x, const Body& y) { return x.object < y.object; });
    for (std::size_t b = 0; b < bodies_.size(); ++b) {
        if (bodies_[b].pad || bodies_[b].terrain_only) continue;
        if (bodies_[b].container) body_of_squad_[bodies_[b].squad] = b;
        else body_of_member_[bodies_[b].member] = b;
    }
    const auto count = bodies_.size();
    neighbours_.resize(count);
    neighbour_candidates_.assign(count, {});
    body_peers_.assign(count, {});
    pair_visits_.assign(count, 0);
    discovered_.assign(count, {});
    discovery_valid_.assign(count, 1);
    pair_blocked_.assign(count, 0);
    pair_blocker_.assign(count, 0);
    body_proposed_.assign(count, {});
    refresh_bodies();
}

std::size_t LandMovement::body_count() const noexcept {
    return static_cast<std::size_t>(std::count_if(bodies_.begin(), bodies_.end(), [](const Body& body) { return !body.terrain_only; }));
}

std::size_t LandMovement::body_index(EntityId id) const {
    const auto at = std::lower_bound(bodies_.begin(), bodies_.end(), id,
        [](const Body& body, EntityId value) { return body.object < value; });
    return at != bodies_.end() && at->object == id ? static_cast<std::size_t>(at - bodies_.begin()) : bodies_.size();
}

bool LandMovement::set_pads(const std::span<const LandPadBody> pads) {
    if (!valid_pads(pads)) return false;
    for (const auto& pad : pads) {
        if (std::any_of(state_.squads.begin(), state_.squads.end(), [&](const auto& row) { return row.object == pad.object; })
            || std::any_of(state_.members.begin(), state_.members.end(), [&](const auto& row) { return row.object == pad.object; }))
            return false;
    }
    if (std::equal(pads.begin(), pads.end(), pads_.begin(), pads_.end())) return true;
    pads_.assign(pads.begin(), pads.end());
    build_bodies();
    return true;
}

// WLPA-95: a formation squad's box is centred on the container, oriented by its facing, with half extents of half the
// span of the members' base offsets widened by their hard extents, plus the container's jiggle distance. The radius is
// the box diagonal. A member that authors no hard extent contributes its soft radius instead.
void LandMovement::refresh_bodies() {
    for (auto& body : bodies_) {
        if (body.pad) {
            // LE-OCCUPY: the pad's hard footprint as one body. Like a container's box (WLPA-95) its disc radius is the box
            // diagonal; the idle-pair test against a container uses the oriented boxes themselves.
            const auto& pad = pads_[body.pad_slot];
            Arithmetic a;
            body.active = false; body.moving = false; body.valid = true;
            body.position = pad.position; body.facing = pad.facing; body.speed = zero;
            body.maximum_speed = zero; body.acceleration = zero; body.assigned_speed = zero; body.collision_speed = zero;
            body.group = pad.group; body.rank = static_cast<std::uint32_t>(pad.group); body.progress = 0;
            body.half_x = pad.half_x; body.half_y = pad.half_y;
            body.radius = a.length({pad.half_x, pad.half_y});
            body.valid = a.valid;
            continue;
        }
        const auto& s = state_.squads[body.squad];
        body.active = s.order == LandMoveOrder::following || s.order == LandMoveOrder::recovering;
        body.moving = moving_order(s);
        body.valid = true;
        if (!body.container) {
            const auto& m = state_.members[body.member];
            body.position = m.position; body.facing = m.facing; body.speed = m.speed;
            body.maximum_speed = m.speed_limit(); body.acceleration = m.profile.acceleration;
            body.assigned_speed = m.assigned_speed; body.collision_speed = m.collision_speed;
            body.group = m.profile.collision_class; body.rank = static_cast<std::uint32_t>(body.group); body.progress = m.progress;
            body.radius = m.profile.radius;
            body.half_x = m.hard_x > zero ? m.hard_x : m.profile.radius;
            body.half_y = m.hard_y > zero ? m.hard_y : m.profile.radius;
            continue;
        }
        body.position = s.position; body.facing = s.facing; body.speed = s.speed;
        body.maximum_speed = s.speed_limit(); body.assigned_speed = s.assigned_speed; body.collision_speed = s.collision_speed;
        body.group = body.single ? state_.members[body.holder].profile.collision_class : s.collision_class;
        body.rank = static_cast<std::uint32_t>(body.group); // WLPA-73: the class order is the ordering rank (every body)
        body.progress = s.progress;
        if (body.terrain_only) continue; // no box: the pair tests skip a body without a radius
        Arithmetic a;
        Fixed low_x, high_x, low_y, high_y, acceleration;
        bool first = true;
        for (const auto index : squad_members_[body.squad]) {
            const auto& m = state_.members[index];
            const auto hx = m.hard_x > zero ? m.hard_x : m.profile.radius;
            const auto hy = m.hard_y > zero ? m.hard_y : m.profile.radius;
            const auto lx = a.sub(m.slot.x, hx), hix = a.add(m.slot.x, hx);
            const auto ly = a.sub(m.slot.y, hy), hiy = a.add(m.slot.y, hy);
            if (first || lx < low_x) low_x = lx;
            if (first || hix > high_x) high_x = hix;
            if (first || ly < low_y) low_y = ly;
            if (first || hiy > high_y) high_y = hiy;
            if (m.profile.acceleration > zero && (acceleration == zero || m.profile.acceleration < acceleration))
                acceleration = m.profile.acceleration;
            first = false;
        }
        const auto two = Fixed::from_raw(2 * Fixed::scale);
        body.half_x = a.add(a.div(a.sub(high_x, low_x), two), s.jiggle);
        body.half_y = a.add(a.div(a.sub(high_y, low_y), two), s.jiggle);
        body.acceleration = acceleration;
        body.radius = a.length({body.half_x, body.half_y});
        // The box rule (WLPA-95) is for formation teams: a single object (hero, bike, lone vehicle) keeps its own radius.
        if (body.single) body.radius = state_.members[body.holder].profile.radius;
        body.valid = a.valid;
    }
}

namespace {
template<class Members>
std::optional<Fixed> squad_hard_radius(const LandMovingSquad& squad, const Members& each_member) {
    Arithmetic a;
    Vec2 low, high;
    Fixed widest;
    bool first = true;
    each_member([&](const LandMovingMember& m) {
        const Vec2 half{m.hard_x > zero ? m.hard_x : m.profile.radius, m.hard_y > zero ? m.hard_y : m.profile.radius};
        const auto from = a.sub(m.slot, half), to = a.add(m.slot, half);
        low = first ? from : Vec2{std::min(low.x, from.x), std::min(low.y, from.y)};
        high = first ? to : Vec2{std::max(high.x, to.x), std::max(high.y, to.y)};
        widest = std::max(widest, a.length(half));
        first = false;
    });
    if (squad.has_formation && !squad.generic_team) {
        const auto two = Fixed::from_raw(2 * Fixed::scale);
        const auto span = a.sub(high, low);
        widest = a.length({a.add(a.div(span.x, two), squad.jiggle), a.add(a.div(span.y, two), squad.jiggle)});
    }
    return first || !a.valid ? std::nullopt : std::optional(widest);
}
} // namespace

std::optional<Fixed> LandMovement::hard_radius(const std::size_t squad) const {
    if (squad >= state_.squads.size()) return std::nullopt;
    return squad_hard_radius(state_.squads[squad], [&](const auto& visit) {
        for (const auto index : squad_members_[squad]) visit(state_.members[index]);
    });
}

std::optional<Fixed> LandMovement::hard_radius(const DetachedSquad& detached) {
    return squad_hard_radius(detached.squad, [&](const auto& visit) { for (const auto& member : detached.members) visit(member); });
}

std::vector<LandMovement::BodyShape> LandMovement::body_shapes() const {
    std::vector<BodyShape> shapes;
    shapes.reserve(bodies_.size());
    for (const auto& body : bodies_) {
        if (!body.valid || body.terrain_only) continue;
        shapes.push_back({body.object, body.position, body.facing, body.radius, body.half_x, body.half_y, body.container, body.pad});
    }
    return shapes;
}

bool LandMovement::same_heading(Fixed x_facing, Fixed y_facing) noexcept {
    Arithmetic a;
    const auto xa = math::sin_cos_turn(x_facing), ya = math::sin_cos_turn(y_facing);
    return a.add(a.mul(xa.cosine, ya.cosine), a.mul(xa.sine, ya.sine)) > Fixed::from_ratio(1, 2).value();
}

void LandMovement::set_boarding(const std::span<const std::pair<EntityId, EntityId>> pairs) {
    boarding_.clear();
    const auto squad_of = [this](const EntityId id) {
        for (std::size_t i = 0; i < state_.squads.size(); ++i) if (state_.squads[i].object == id) return i;
        for (const auto& member : state_.members) if (member.object == id) return member.squad;
        return state_.squads.size();
    };
    for (const auto& [entrant, host] : pairs) {
        const auto walker = squad_of(entrant), target = squad_of(host);
        if (walker < state_.squads.size() && target < state_.squads.size()) boarding_.emplace_back(walker, target);
    }
}

void LandMovement::set_airborne(const std::span<const EntityId> squads) {
    airborne_.clear();
    for (std::size_t i = 0; i < state_.squads.size(); ++i)
        if (std::find(squads.begin(), squads.end(), state_.squads[i].object) != squads.end()) airborne_.push_back(i);
}

bool LandMovement::airborne(const Body& body) const noexcept {
    return std::binary_search(airborne_.begin(), airborne_.end(), body.squad);
}

bool LandMovement::body_overlapped(const std::size_t squad, const std::span<const EntityId> ignored) {
    refresh_bodies();
    const auto skipped = [&](const Body& other) {
        return other.terrain_only || other.squad == squad
            || (!other.pad && std::find(ignored.begin(), ignored.end(), state_.squads[other.squad].object) != ignored.end());
    };
    for (const auto& own : bodies_) {
        if (own.pad || own.terrain_only || own.squad != squad) continue;
        for (const auto& other : bodies_)
            if (!skipped(other) && box_overlap(own, other) > zero) return true;
    }
    return false;
}

bool LandMovement::crushes(const Body& x, const Body& y) const noexcept {
    if (x.pad || y.pad || x.holder >= crush_policy_.size() || y.holder >= crush_policy_.size()) return false;
    const auto& a = crush_policy_[x.holder];
    const auto& b = crush_policy_[y.holder];
    return a.side >= 0 && b.side >= 0 && a.side != b.side && x.active && a.crusher
        && (b.squashable || (a.supercrusher && b.by_supercrusher));
}

bool LandMovement::scatters_from(const Body& x, const Body& y) const noexcept {
    // A generic team shares one route, so one of its bodies cannot run alone: it stays, as before.
    return crushes(x, y) && crush_policy_[y.holder].scatters && !y.generic;
}

bool LandMovement::passes_through(const Body& x, const Body& y) const noexcept {
    if (airborne(x) || airborne(y) || crushes(x, y) || crushes(y, x)) return true;
    for (const auto& [walker, host] : boarding_)
        if ((x.squad == walker && y.squad == host) || (y.squad == walker && x.squad == host)) return true;
    return false;
}

bool LandMovement::soft_opposed(const Body& x, const Body& y, bool enabled) noexcept {
    if (!enabled || x.squad == y.squad || x.generic || y.generic || !x.active || !y.active
        || !soft_group(x.group) || !soft_group(y.group)) return false;
    if (!same_heading(x.facing, y.facing) || x.assigned_speed == zero || y.assigned_speed == zero) return true;
    // A leader that has stopped (collision speed zero: refused by terrain, held by a third body) leaves its follower
    // waiting for ever behind a same-direction row; only the body ahead is read, a held follower must not release itself.
    return (ahead_of(x, y) ? x : y).collision_speed == zero;
}

bool LandMovement::ahead_of(const Body& x, const Body& y) noexcept {
    Arithmetic a;
    const auto xa = math::sin_cos_turn(x.facing), ya = math::sin_cos_turn(y.facing);
    // One score for the pair, taken from the lower object id, so exactly one of the two is ahead.
    const bool x_low = x.object < y.object;
    const auto& low = x_low ? x : y; const auto& high = x_low ? y : x;
    const auto score = a.add(a.mul(a.sub(low.position.x, high.position.x), a.add(xa.cosine, ya.cosine)),
        a.mul(a.sub(low.position.y, high.position.y), a.add(xa.sine, ya.sine)));
    return x_low == (score >= zero);
}

bool LandMovement::leads(const Body& x, const Body& y, bool enabled) noexcept {
    if (!enabled || x.squad == y.squad || x.generic || y.generic || !x.container || !y.container || !x.active || !y.active
        || !soft_group(x.group) || !soft_group(y.group) || !same_heading(x.facing, y.facing)) return false;
    return ahead_of(x, y);
}

// WLPA-95: two idle teams are separating their existing boxes. A new move below the
// push, or a peer that sets off, needs the ordinary path and formation rules again.
bool LandMovement::idle_team_push(const LandContact& row, const Body& actor) const {
    if (row.state != LandContactState::infantry_push || !row.installed || row.route_actor != actor.object
        || !actor.container || !soft_group(actor.group) || squad_members_[actor.squad].size() < 2) return false;
    const auto& squad = state_.squads[actor.squad];
    if (squad.next_node < squad.path.nodes.size()) return false;
    const auto peer = body_index(row.first == actor.object ? row.second : row.first);
    return peer < bodies_.size() && bodies_[peer].container && !bodies_[peer].pad && !bodies_[peer].moving
        && soft_group(bodies_[peer].group) && squad_members_[bodies_[peer].squad].size() > 1;
}

// Oriented-box intersection coefficient (the stopped-pair overlap measure): the least over the four box axes of
// 1 - |centre offset on the axis| / (summed projections), zero on any axis that separates, at most one.
Fixed LandMovement::box_overlap(const Body& x, const Body& y) {
    Arithmetic a;
    const auto xa = math::sin_cos_turn(x.facing), ya = math::sin_cos_turn(y.facing);
    const Vec2 xu{xa.cosine, xa.sine}, xv{a.sub(zero, xa.sine), xa.cosine};
    const Vec2 yu{ya.cosine, ya.sine}, yv{a.sub(zero, ya.sine), ya.cosine};
    const auto offset = a.sub(y.position, x.position);
    Fixed result = one;
    for (const auto axis : {xu, xv, yu, yv}) {
        const auto project = [&](const Body& body, Vec2 u, Vec2 v) {
            return a.add(absolute(a.mul(body.half_x, dot(a, axis, u))), absolute(a.mul(body.half_y, dot(a, axis, v))));
        };
        const auto total = a.add(project(x, xu, xv), project(y, yu, yv));
        Fixed coefficient;
        if (total > zero) {
            const auto distance = absolute(dot(a, axis, offset));
            if (distance <= total) coefficient = a.sub(one, a.div(distance, total));
        }
        result = std::min(result, coefficient);
    }
    return a.valid ? result : zero;
}

// Project sweep guard for WLPA-57. Only refine the disc test when the order
// itself ends inside the parked vehicle's disc. Enclose the whole translation
// in the moving box's axes so a clear endpoint cannot admit a step through it.
bool LandMovement::clear_vehicle_approach(const Body& mover, const Body& parked, Vec2 from, Vec2 to) const {
    if (!mover.moving || parked.moving || mover.group < units::LandCollisionGroup::vehicle
        || parked.group < units::LandCollisionGroup::vehicle || !mover.container || !parked.container) return false;
    const auto& squad = state_.squads[mover.squad];
    if (squad.path.nodes.empty()) return false;
    const auto end = squad.path.nodes.back();
    if (squad.temporary_first && (squad.temporary_path.nodes.empty() || squad.temporary_path.nodes.back() != end)) return false;
    Arithmetic a;
    if (a.length(a.sub(end, parked.position)) >= a.add(mover.radius, parked.radius)) return false;
    auto swept = mover;
    swept.position = end;
    if (!a.valid || box_overlap(swept, parked) > zero) return false;
    if (from == end && to == end) return true;
    const auto half = a.mul(a.sub(to, from), Fixed::from_raw(Fixed::scale / 2));
    swept.position = a.add(from, half);
    const auto axis = forward(mover.facing);
    swept.half_x = a.add(swept.half_x, absolute(dot(a, half, axis)));
    swept.half_y = a.add(swept.half_y, absolute(dot(a, half, {a.sub(zero, axis.y), axis.x})));
    return a.valid && box_overlap(swept, parked) == zero;
}

std::optional<LandMovement::DetachedSquad> LandMovement::detach_squad(const EntityId object) {
    const auto squad = std::find_if(state_.squads.begin(), state_.squads.end(),
        [object](const auto& row) { return row.object == object; });
    if (squad == state_.squads.end()) return std::nullopt;
    const auto index = static_cast<std::size_t>(squad - state_.squads.begin());
    DetachedSquad detached{*squad, {}};
    for (const auto& member : state_.members)
        if (member.squad == index) detached.members.push_back(member);
    if (detached.members.empty()) return std::nullopt;
    // Apply to a copy so an invalid intermediate state cannot lose the original roster.
    auto next = from_checkpoint(state_, pads_);
    if (!next) return std::nullopt;
    for (const auto& member : detached.members)
        if (!next->remove_member(member.object)) return std::nullopt;
    const bool reference = reference_pair_scans_, repulsion = straggler_repulsion_;
    const auto fleeing = fleeing_speed_;
    *this = std::move(*next);
    reference_pair_scans_ = reference; straggler_repulsion_ = repulsion;
    set_fleeing_speed(fleeing);
    return detached;
}

bool LandMovement::restore_squad(DetachedSquad detached, const math::Vec2 position) {
    if (detached.members.empty()) return false;
    auto saved = state_;
    auto& squad = detached.squad;
    math::Fixed dx, dy;
    if (!math::try_subtract(position.x, squad.position.x, dx)
        || !math::try_subtract(position.y, squad.position.y, dy)) return false;
    squad.position = position;
    squad.research_maximum.reset(); // the live roster rebinds any research held at exit
    squad.path = {}; squad.next_node = 0; squad.order = LandMoveOrder::idle;
    squad.speed = {}; squad.assigned_speed = {}; squad.collision_speed = {};
    squad.temporary_path = {}; squad.temporary_next = 0; squad.temporary_first = 0; squad.temporary_second = 0;
    squad.yielding_to = 0; squad.blocker_progress = 0; squad.formation = 0; squad.formation_slot = {};
    squad.terrain_blocked = false; squad.terrain_target = {}; squad.turning = false; squad.awaiting_splice = false;
    const auto index = saved.squads.size();
    saved.squads.push_back(std::move(squad));
    for (auto& member : detached.members) {
        if (!math::try_add(member.position.x, dx, member.position.x)
            || !math::try_add(member.position.y, dy, member.position.y)) return false;
        member.squad = index; member.speed = {}; member.stop_velocity = {};
        member.walker.cursor = member.walker.move_step = {}; member.walker.variant = 0; member.walker.pivot = {}; member.walker.turn_only = false;
        member.research_maximum.reset();
        member.assigned_speed = {}; member.collision_speed = {}; member.collision_lock = 0;
        member.state = LandWalkState::stopped; member.next_node = 0; member.temporary_next = 0;
        member.deployment_frame = {}; member.gates.deployment_almost_finished = false;
        member.terrain_blocked = false; member.terrain_target = {};
        member.strafe_leg = {}; member.strafe_height = {}; member.strafe_length = {};
        saved.members.push_back(std::move(member));
    }
    std::sort(saved.members.begin(), saved.members.end(), [](const auto& a, const auto& b) { return a.object < b.object; });
    auto rebuilt = from_checkpoint(std::move(saved), pads_);
    if (!rebuilt) return false;
    const bool reference = reference_pair_scans_, repulsion = straggler_repulsion_;
    const auto fleeing = fleeing_speed_;
    *this = std::move(*rebuilt);
    reference_pair_scans_ = reference; straggler_repulsion_ = repulsion;
    set_fleeing_speed(fleeing);
    return true;
}

bool LandMovement::remove_member(const EntityId object) {
    const auto member = std::lower_bound(state_.members.begin(), state_.members.end(), object,
        [](const auto& row, EntityId id) { return row.object < id; });
    if (member == state_.members.end() || member->object != object) return false;
    const auto squad_index = member->squad;
    const auto squad_id = state_.squads[squad_index].object;
    // A removed endpoint cannot retain a late contact or a temporary route in another squad.
    for (std::size_t i = 0; i < state_.squads.size(); ++i) {
        auto& squad = state_.squads[i];
        if (squad.temporary_first == object || squad.temporary_second == object) drop_detour(state_, i);
        if (squad.yielding_to == object || squad.yielding_to == squad_id) {
            squad.yielding_to = 0; squad.blocker_progress = 0;
            if (squad.order == LandMoveOrder::yielded) squad.order = LandMoveOrder::recovering;
        }
    }
    std::erase_if(state_.contacts, [object](const auto& row) { return row.first == object || row.second == object; });
    state_.members.erase(member);
    if (std::none_of(state_.members.begin(), state_.members.end(), [squad_index](const auto& row) { return row.squad == squad_index; })) {
        // The last soldier of a formation squad takes its container body with it.
        for (std::size_t i = 0; i < state_.squads.size(); ++i)
            if (state_.squads[i].temporary_first == squad_id || state_.squads[i].temporary_second == squad_id) drop_detour(state_, i);
        std::erase_if(state_.contacts, [squad_id](const auto& row) { return row.first == squad_id || row.second == squad_id; });
        state_.squads.erase(state_.squads.begin() + static_cast<std::ptrdiff_t>(squad_index));
        for (auto& survivor : state_.members) if (survivor.squad > squad_index) --survivor.squad;
    }
    // Death is a sparse ordered lifecycle operation. Rebuild scratch once per removal;
    // ordinary per-member movement and occupancy preparation remain partitioned.
    auto rebuilt = from_checkpoint(std::move(state_), pads_);
    if (!rebuilt) return false;
    const bool reference = reference_pair_scans_, repulsion = straggler_repulsion_;
    const auto fleeing = fleeing_speed_;
    *this = std::move(*rebuilt);
    reference_pair_scans_ = reference; straggler_repulsion_ = repulsion;
    set_fleeing_speed(fleeing);
    return true;
}

// WLPA-45: notification invalidates both endpoints immediately, before another ordinary turn.
void LandMovement::invalidate_contacts(std::size_t squad) {
    const auto clear_route = [&](std::size_t index) {
        auto& s = state_.squads[index];
        s.temporary_first = 0; s.temporary_second = 0; s.temporary_next = 0;
        s.temporary_path.nodes.clear();
        settle_routeless(s);
        for (const auto member : squad_members_[index]) {
            state_.members[member].collision_lock = 0;
            state_.members[member].temporary_next = 0;
        }
    };
    for (auto& contact : state_.contacts) {
        bool addressed = false;
        for (const auto& body : bodies_) if (body.squad == squad)
            addressed |= contact.first == body.object || contact.second == body.object;
        if (!addressed) continue;
        contact.state = LandContactState::resolved;
        contact.first_stopped = false; contact.second_stopped = false;
        contact.first_speed_limit.reset(); contact.second_speed_limit.reset();
        for (std::size_t index = 0; index < state_.squads.size(); ++index)
            if (state_.squads[index].temporary_first == contact.first
                && state_.squads[index].temporary_second == contact.second) clear_route(index);
    }
    clear_route(squad);
    bind_fleeing(state_, fleeing_speed_);
}

// WLPA-105: a new order path. A squad that a contact route holds gives that route up (it was planned to the old order's
// end). Any other squad keeps its contact rows; only a moving pair whose route the other body walks round or past this one
// starts its resolution again, two ticks later.
void LandMovement::contact_path_changed(std::size_t squad) {
    if (state_.squads[squad].temporary_first) { invalidate_contacts(squad); return; }
    const auto due = state_.tick <= std::numeric_limits<std::uint64_t>::max() - 2 ? state_.tick + 2 : state_.tick;
    for (auto& contact : state_.contacts) {
        if (!contact.installed || contact.kind != LandContactKind::moving_moving
            || (contact.state != LandContactState::path_around && contact.state != LandContactState::pass)) continue;
        bool addressed = false;
        for (const auto& body : bodies_) if (body.squad == squad)
            addressed |= contact.first == body.object || contact.second == body.object;
        const auto actor = body_index(contact.route_actor);
        if (addressed && actor < bodies_.size() && bodies_[actor].squad != squad) contact.restart_tick = due;
    }
}

bool LandMovement::place_under_route(std::size_t index, LandPath path) {
    if (!held_by_contact(index) || path.status != LandPathStatus::found || path.nodes.size() < 2) return false;
    auto& s = state_.squads[index];
    s.path = std::move(path); s.next_node = 1; s.awaiting_splice = false;
    if (turn_limits(index).walking) s.turn_start_heading = s.facing;
    if (s.generic_team) for (const auto member : squad_members_[index]) state_.members[member].next_node = 1;
    return true;
}

void set_land_move_trace_sink(LandMoveTraceSink sink) noexcept { g_trace_sink.store(sink, std::memory_order_release); }

bool LandMovement::install_path(std::size_t index, LandPath path, std::uint64_t start,
    const LandFormationSettings* formation) {
    if (index >= state_.squads.size() || path.status != LandPathStatus::found || path.nodes.empty()
        || path.nodes.front() != state_.squads[index].position) return false;
    auto& s = state_.squads[index];
    const bool was_moving = active(s.order);
    // WLPA-103: the admission sample of the path this one replaces, while it is still ahead. It comes a tick after its
    // order, so tick 0 never holds one.
    const bool admission_pending = s.path.status == LandPathStatus::found && s.following_start >= state_.tick
        && s.following_start > 0;
    const auto pending_start = s.following_start;
    auto departure = s.facing;
    // The old leg owns the admission sample. If already inside braking
    // distance, the next footfall must still select an end clip.
    if ((s.order == LandMoveOrder::dropped || was_moving) && !s.has_formation && !s.temporary_first
        && !s.awaiting_splice && s.path.nodes.size() == 2 && s.next_node == 1
        && path.nodes.size() == 2 && squad_members_[index].size() == 1) {
        auto& m = state_.members[squad_members_[index].front()];
        if (m.walker.pivot_ticks[0] && m.state == LandWalkState::moving && m.speed > zero) {
            Arithmetic a;
            const auto prior = walking_heading(a, s.path.nodes.front(), s.path.nodes.back(), s.position, formation);
            if (prior && a.valid) departure = *prior;
            if (m.profile.deceleration > zero && a.length(a.sub(s.path.nodes.back(), m.position))
                <= stopping_distance(m.speed, m.profile.deceleration) && a.valid)
                m.state = LandWalkState::stopping;
        }
    }
    contact_path_changed(index);
    s.path = std::move(path); s.next_node = 1; s.following_start = start;
    s.turn_start_heading = departure; s.awaiting_splice = false;
    s.order = LandMoveOrder::following; s.yielding_to = 0; s.blocker_progress = 0;
    s.straggler_wait_remaining = land_straggler_wait_visits;
    for (const auto member : squad_members_[index]) state_.members[member].straggler_best_lag = Fixed::from_raw(-1);
    // WLPA-68: a path accepted from a non-moving order first turns the squad in place; a squad already
    // moving keeps rotating while it translates. A squad already turning stays turning: a re-order only
    // replaces the heading it turns toward (the retail turning service re-reads the desired facing from the
    // current path every service; only the idle state enters turning). A squad with no positive turn rate
    // never enters the state.
    bool can_turn = !squad_members_[index].empty();
    for (const auto member : squad_members_[index]) can_turn = can_turn && state_.members[member].profile.turn_rate > zero;
    const bool was_turning = s.turning;
    s.turning = !s.generic_team && can_turn && (!was_moving || s.turning);
    if (s.turning && !s.has_formation && squad_members_[index].size() == 1) {
        auto& member = state_.members[squad_members_[index].front()];
        auto& step = member.walker.pivot;
        member.walker.turn_only = false;
        // A replacement drops the previous path before installing this one.
        // Keep a moving body on the stride until it actually plants its feet.
        if (step.clip) {
            if (step.clip % pivot_side_count) step.exit_after_step = true;
        } else if (member.walker.frames[1] && member.walker.pivot_rate > zero
            && member.profile.deceleration > zero && (member.speed > zero || member.walker.variant)) {
            s.turning = false;
        }
    }
    if (s.turning && !was_turning && !s.has_formation) {
        // WLPA-91: a single object (no team container) walks off at once, rotating as it goes, when its first heading error
        // is within one frame's turn or within the move-start angle and its first corner keeps some speed. Only the team
        // container always turns in place first.
        const auto limits = turn_limits(index);
        Arithmetic a;
        for (std::size_t n = 1; n < s.path.nodes.size(); ++n) {
            const auto delta = a.sub(s.path.nodes[n], s.position);
            if (delta.x == zero && delta.y == zero) continue;
            const auto heading = math::atan2_turn(delta.y, delta.x);
            if (!a.valid || !heading) break;
            const auto error = absolute(math::wrap_turn(a.sub(heading.value(), s.facing)));
            const auto frame_turn = a.mul(limits.turn_rate, Fixed::from_ratio(1, logical_frames_per_second).value());
            const bool within_start_angle = error <= limits.close_enough
                && path_corner_fraction(s.path.nodes, n - 1, s.turn_start_heading, limits) > zero;
            if (!a.valid || (error > frame_turn && !within_start_angle)) break;
            if (squad_members_[index].size() == 1) {
                auto& member = state_.members[squad_members_[index].front()];
                if (needs_hull_pivot(member, heading.value())) break;
                const auto& profile = member.profile;
                // WLPA-102: only after admission, avoid a burst of in-place yaw
                // where the cosine would hold a standing hover at zero speed.
                // Preserve normal steering on shallow departures.
                if (within_start_angle && error >= Fixed::from_raw(Fixed::scale / 4)
                    && s.speed == zero && member.speed == zero && profile.secondary_angle > zero
                    && profile.secondary_max > zero
                    && profile.secondary_in_place > profile.secondary_min) {
                    s.turn_start_heading = s.facing = member.facing = heading.value();
                }
            }
            s.turning = false;
            break;
        }
    }
    // Both kinds of standing departure spend the admission sample at rest.
    // A redirect already has a running stride or pivot clock.
    // WLPA-103: once per standing start. A re-order before that sample keeps it.
    if (!was_turning && !s.has_formation && squad_members_[index].size() == 1) {
        const auto& m = state_.members[squad_members_[index].front()];
        if (m.state == LandWalkState::stopped && !m.walker.pivot.clip && m.walker.pivot_ticks[0]) {
            if (admission_pending) s.following_start = pending_start;
            else if (s.following_start < std::numeric_limits<std::uint64_t>::max()) ++s.following_start;
        }
    }
    if (s.turning) {
        // Logging only: a turn from standing, or a re-order that retargets a turn already under way.
        LandMoveTrace event;
        event.kind = was_turning ? LandMoveTrace::Kind::turn_retarget : LandMoveTrace::Kind::turn_enter;
        event.tick = state_.tick; event.squad = s.object; event.has_old_heading = true;
        event.old_heading = event.new_heading = s.facing;
        emit_trace(event);
    }
    if (s.generic_team) for (const auto member : squad_members_[index]) state_.members[member].next_node = 1;
    return true;
}
bool LandMovement::turn_towards(std::size_t index, Vec2 point, std::uint64_t start) {
    if (index >= state_.squads.size() || squad_members_[index].size() != 1) return false;
    auto& s = state_.squads[index];
    auto& member = state_.members[squad_members_[index].front()];
    if (s.generic_team || s.has_formation || s.speed > zero || member.profile.turn_rate <= zero) return false;
    // LC-31: the body turns where it stands. The last move can leave the squad centre ahead of it.
    if (member.speed == zero) s.position = member.position;
    // The turn is the standing start of a route (WLPA-68): one unit towards the point gives the heading. The caller
    // drops the order once the heading is met, before the first step.
    Arithmetic a;
    const auto delta = a.sub(point, s.position);
    const auto distance = a.length(delta);
    if (!a.valid || distance <= zero) return false;
    const auto ahead = a.add(s.position, a.mul(delta, a.div(one, distance)));
    if (!a.valid || ahead == s.position) return false;
    const bool pivots = member.walker.pivot_ticks[0] || member.walker.pivot_ticks[pivot_side_count];
    const bool under_way = turning_on_spot(index) && s.turning;
    if (under_way && s.path.nodes.back() == ahead) return true;
    if (pivots && !member.walker.pivot.clip) {
        // A walker leaves its legs alone inside the tolerance its turns end with.
        const auto heading = math::atan2_turn(delta.y, delta.x);
        const auto limit = std::min(member.profile.close_enough_angle, Fixed::from_ratio(10, 360).value());
        if (!heading || absolute(math::wrap_turn(a.sub(heading.value(), s.facing))) <= limit) return false;
    }
    // A planted walker spends the admission sample at rest, as at every standing departure. A turn under way keeps its clock.
    if (under_way) start = s.following_start;
    else if (pivots && member.state == LandWalkState::stopped && start < std::numeric_limits<std::uint64_t>::max()) ++start;
    invalidate_contacts(index);
    s.path = {};
    s.path.status = LandPathStatus::found; s.path.nodes = {s.position, ahead}; s.path.length = one;
    s.next_node = 1; s.following_start = start;
    s.turn_start_heading = s.facing; s.awaiting_splice = false;
    s.order = LandMoveOrder::following; s.yielding_to = 0; s.blocker_progress = 0;
    s.straggler_wait_remaining = land_straggler_wait_visits;
    s.turning = true;
    member.walker.turn_only = pivots;
    return true;
}
void LandMovement::settle(const std::size_t index, const bool replaced) {
    if (!single_body(index)) return;
    auto& s = state_.squads[index];
    const auto& member = state_.members[squad_members_[index].front()];
    if (s.generic_team || s.has_formation || s.speed != zero || member.speed != zero || s.position == member.position) return;
    static_cast<void>(drop_order(index, replaced));
    s.position = member.position;
}
bool LandMovement::turning_on_spot(std::size_t index) const {
    if (!single_body(index)) return false;
    const auto& s = state_.squads[index];
    return s.order == LandMoveOrder::following && s.speed == zero && s.next_node == 1 && s.path.nodes.size() == 2
        && s.path.nodes.front() == s.position && s.path.length == one;
}
std::optional<Vec2> LandMovement::splice_anchor(std::size_t index) const {
    if (index >= state_.squads.size()) return std::nullopt;
    const auto& s = state_.squads[index];
    if (s.generic_team || s.order != LandMoveOrder::following || s.speed <= zero || s.turning || s.temporary_first != 0
        || state_.tick < s.following_start || s.path.status != LandPathStatus::found
        || s.next_node >= s.path.nodes.size()) return std::nullopt;
    return s.path.nodes[s.next_node];
}

std::optional<Vec2> LandMovement::bounded_splice_anchor(std::size_t index) const {
    const auto end = splice_anchor(index);
    if (!end) return std::nullopt;
    const auto& s = state_.squads[index];
    Arithmetic a;
    const auto delta = a.sub(*end, s.position);
    const auto length = a.length(delta);
    const auto seconds = Fixed::from_ratio(land_reorder_lookahead_ticks, logical_frames_per_second).value();
    const auto distance = a.mul(s.speed, seconds);
    if (!a.valid || distance >= length || distance <= zero) return end;
    const auto anchor = a.add(s.position, a.mul(delta, a.div(distance, length)));
    return a.valid && anchor != s.position ? std::optional<Vec2>{anchor} : end;
}

void LandMovement::cut_splice_anchor(std::size_t index, Vec2 anchor) {
    auto& s = state_.squads[index];
    s.path.nodes.resize(s.next_node + 1);
    s.path.nodes.back() = anchor;
    s.awaiting_splice = true; // WLPA-90: the cut end is not a destination; the squad does not brake for it
}

LandMovement::SpliceResult LandMovement::splice_path(std::size_t index, LandPath path) {
    const auto anchor = splice_anchor(index);
    if (!anchor || path.status != LandPathStatus::found || path.nodes.empty() || path.nodes.front() != *anchor)
        return SpliceResult::rejected;
    auto& s = state_.squads[index];
    // WLPA-89: the corner at the anchor keeps the walk when its turn speed (WLPA-90) is above zero. A single object (no
    // team container) also needs its heading error within one frame's turn or the move-start angle (WLPA-91). A squad
    // with a non-turning member never turns in place (install_path) and has no corner limit.
    Arithmetic a;
    const auto limits = turn_limits(index);
    if (limits.turns) {
        const auto incoming = a.sub(*anchor, s.position);
        const auto incoming_length = a.length(incoming);
        Vec2 heading_in = forward(s.facing);
        if (a.valid && incoming_length > zero)
            heading_in = {a.div(incoming.x, incoming_length), a.div(incoming.y, incoming_length)};
        for (std::size_t n = 1; n < path.nodes.size(); ++n) {
            const auto outgoing = a.sub(path.nodes[n], *anchor);
            if (outgoing.x == zero && outgoing.y == zero) continue;
            if (!a.valid) return SpliceResult::rejected;
            bool smooth = land_corner_fraction(heading_in, outgoing, limits) > zero;
            if (smooth && !s.has_formation) {
                // Retail compares the first heading with the object's current facing, not its travel direction.
                const auto out_angle = math::atan2_turn(outgoing.y, outgoing.x);
                if (!out_angle) return SpliceResult::rejected;
                const auto error = absolute(math::wrap_turn(a.sub(out_angle.value(), s.facing)));
                const auto frame_turn = a.mul(limits.turn_rate, Fixed::from_ratio(1, logical_frames_per_second).value());
                smooth = a.valid && (error <= frame_turn || error <= limits.close_enough);
            }
            if (!smooth) return SpliceResult::sharp;
            break;
        }
        if (!a.valid) return SpliceResult::rejected;
    }
    LandPath spliced = std::move(path);
    if (s.position != spliced.nodes.front()) {
        spliced.length = a.add(spliced.length, a.length(a.sub(spliced.nodes.front(), s.position)));
        spliced.nodes.insert(spliced.nodes.begin(), s.position);
        if (!a.valid) return SpliceResult::rejected;
    }
    contact_path_changed(index);
    s.path = std::move(spliced); s.next_node = 1;
    s.turn_start_heading = s.facing; s.awaiting_splice = false;
    s.yielding_to = 0; s.blocker_progress = 0;
    s.straggler_wait_remaining = land_straggler_wait_visits;
    for (const auto member : squad_members_[index]) state_.members[member].straggler_best_lag = Fixed::from_raw(-1);
    return SpliceResult::installed;
}
bool LandMovement::yield(std::size_t index, EntityId blocker, std::uint64_t progress) {
    if (index >= state_.squads.size() || !blocker || blocker == state_.squads[index].object
        || !active(state_.squads[index].order)) return false;
    auto& s = state_.squads[index];
    s.order = LandMoveOrder::yielded; s.yielding_to = blocker; s.blocker_progress = progress;
    return true;
}
bool LandMovement::observe_progress(std::size_t index, EntityId blocker, std::uint64_t progress) {
    if (index >= state_.squads.size()) return false;
    auto& s = state_.squads[index];
    if (s.order != LandMoveOrder::yielded || s.yielding_to != blocker || progress <= s.blocker_progress) return false;
    s.blocker_progress = progress; s.order = LandMoveOrder::recovering;
    return true;
}
// LR7-11/12. The next movement publication commits the adjusted footprint.
void LandMovement::align_duelist(std::size_t index, Vec2 destination, Fixed facing, Fixed speed) {
    if (!single_body(index)) return;
    auto& squad = state_.squads[index];
    auto& member = state_.members[squad_members_[index].front()];
    static_cast<void>(drop_order(index));
    squad.path = {};
    squad.next_node = member.next_node = 0;
    squad.position = member.position = destination;
    squad.facing = member.facing = facing;
    squad.speed = member.stop_velocity = {};
    member.speed = std::min(speed, member.speed_limit());
    member.state = member.speed > zero ? LandWalkState::moving : LandWalkState::stopped;
    squad.turning = false;
    duel_members_.push_back(member.object);
}

bool LandMovement::turn_in_place(std::size_t index, Vec2 point, Fixed turret_yaw_degrees) {
    if (index >= state_.squads.size() || squad_members_[index].size() != 1) return false;
    auto& squad = state_.squads[index];
    auto& member = state_.members[squad_members_[index].front()];
    if (squad.generic_team || member.profile.turn_rate <= zero) return false;
    // WLAB-35: the previous move can leave the squad centre ahead of
    // this lone body. Once the pivot ends, idle steering would face that
    // old slot again and pull the point out of the turret's yaw range.
    if (!squad.has_formation) squad.position = member.position;
    squad.turning = false;
    // WLAB-35, LR13-17/18. During the start clip there is no running
    // stride to finish. Retaining speed here brakes on the spot and can
    // even start a stop clip when the old departure clock runs out.
    if (!squad.has_formation && member.state == LandWalkState::starting
        && member.walker.pivot_ticks[0] && accelerates_during_start(member)) {
        squad.speed = squad.assigned_speed = squad.collision_speed = zero;
        member.speed = member.assigned_speed = member.collision_speed = zero;
        member.stop_velocity = member.transition_frame = member.walker.cursor = member.walker.move_step = zero;
        member.state = LandWalkState::stopped;
    }
    if (member.position == point) return false;
    Arithmetic a;
    const auto delta = a.sub(point, member.position);
    const auto heading = math::atan2_turn(delta.y, delta.x);
    if (!a.valid || !heading || (math::wrap_turn(heading.value()) == math::wrap_turn(member.hull_facing())
        && (squad.has_formation || !point_stride(member)))) return false;
    // Let a planted walker use its gun inside the ordinary corner tolerance.
    // A small residual from the last stride must not start a whole leg cycle.
    if (member.walker.pivot_rate > zero && !member.walker.pivot.clip && member.speed == zero
        && !member.walker.variant && turret_yaw_degrees > zero) {
        const auto limit = std::min(member.profile.close_enough_angle,
            a.div(std::min(turret_yaw_degrees, Fixed::from_integer(10).value()), Fixed::from_integer(360).value()));
        if (absolute(math::wrap_turn(a.sub(heading.value(), member.hull_facing()))) <= limit) return false;
    }
    squad.order = LandMoveOrder::idle;
    squad.path = {};
    squad.next_node = 0;
    squad.awaiting_splice = false;
    // There is no first corner on an idle pivot. Its saved reference
    // heading holds the requested bearing until the turn completes.
    squad.facing = member.facing;
    squad.turn_start_heading = heading.value();
    // The stationary turret order spends two samples at rest before
    // opening the step. The mount can already track the point. A moving
    // foot or an existing pivot carries its own clock through a redirect.
    constexpr std::uint64_t point_admission = 2;
    const bool planted = turret_yaw_degrees > zero && member.walker.pivot_ticks[0]
        && !member.walker.pivot.clip && !member.walker.variant && member.speed == zero;
    squad.following_start = state_.tick;
    if (planted && state_.tick <= std::numeric_limits<std::uint64_t>::max() - point_admission)
        squad.following_start += point_admission;
    squad.turning = true;
    return true;
}

LandMovement::PivotStop LandMovement::finish_turn_step(std::size_t index, Fixed seconds) {
    if (!single_body(index)) return PivotStop::none;
    auto& squad = state_.squads[index];
    auto& walker = state_.members[squad_members_[index].front()].walker;
    if (squad.order != LandMoveOrder::idle || !squad.turning || !walker.pivot.clip) return PivotStop::none;
    const auto phase = (walker.pivot.clip - 1U) % pivot_side_count;
    // With no yaw left the opening hands directly to the same side's exit.
    if (phase == 0U || phase == 4U) {
        squad.turn_start_heading = squad.facing;
        return phase == 0U ? PivotStop::opening : PivotStop::committed;
    }
    Arithmetic a;
    const auto yaw = math::wrap_turn(a.sub(squad.turn_start_heading, squad.facing));
    // A step that turns away from the heading adds no yaw, as in the turn service.
    const bool left = walker.pivot.clip <= pivot_side_count;
    if (yaw == zero || (yaw > zero) != left) return PivotStop::none;
    // Aim the turn at the pose this step ends in. The ordinary turn service then plants the walker there.
    const auto ticks = static_cast<std::int64_t>(walker.pivot_ticks[walker.pivot.clip - 1U] - walker.pivot.elapsed);
    const auto budget = pivot_budget(a.mul(walker.pivot.rate, seconds), walker.pivot.rate);
    const auto rest = std::min(absolute(yaw), a.mul(budget, Fixed::from_integer(ticks).value()));
    const auto heading = math::wrap_turn(a.add(squad.facing, left ? rest : a.sub(zero, rest)));
    if (!a.valid) return PivotStop::none;
    squad.turn_start_heading = heading;
    return PivotStop::committed;
}

std::optional<Vec2> LandMovement::brake(std::size_t index) {
    if (index >= state_.squads.size()) return std::nullopt;
    auto& s = state_.squads[index];
    if (!s.has_formation || s.generic_team || s.order != LandMoveOrder::following || s.temporary_first != 0
        || s.speed <= zero || s.next_node >= s.path.nodes.size()) return std::nullopt;
    const auto limits = turn_limits(index);
    if (!limits.turns) return std::nullopt; // such a squad does not brake for a path end either
    Arithmetic a;
    auto left = stopping_distance(s.speed, limits.deceleration);
    auto at = s.position;
    for (auto n = s.next_node; n < s.path.nodes.size(); ++n) {
        const auto delta = a.sub(s.path.nodes[n], at);
        const auto length = a.length(delta);
        if (length > left) {
            const auto end = a.add(at, a.mul(delta, a.div(left, length)));
            if (!a.valid) return std::nullopt;
            s.path.nodes.resize(n + 1);
            s.path.nodes.back() = end;
            break;
        }
        left = a.sub(left, length);
        at = s.path.nodes[n];
    }
    if (!a.valid) return std::nullopt;
    s.awaiting_splice = false;
    return s.path.nodes.back();
}

void LandMovement::restart_point_approach(std::size_t index) {
    if (!single_body(index)) return;
    auto& squad = state_.squads[index];
    auto& member = state_.members[squad_members_[index].front()];
    // The aligned replacement is already admitted. The new start resets
    // walking speed but retains the previous stop speed until the next stop.
    squad.speed = squad.assigned_speed = squad.collision_speed = zero;
    member.speed = member.assigned_speed = member.collision_speed = zero;
    member.transition_frame = member.walker.cursor = member.walker.move_step = zero;
    member.walker.variant = 0;
    member.state = LandWalkState::starting;
}

void LandMovement::finish_point_approach(std::size_t index, Vec2 point, Fixed turret_yaw_degrees) {
    if (!single_body(index)) return;
    auto& squad = state_.squads[index];
    auto& member = state_.members[squad_members_[index].front()];
    static_cast<void>(drop_order(index));
    squad.path = {};
    squad.next_node = member.next_node = 0;
    squad.turning = squad.awaiting_splice = false;
    squad.position = member.position;
    squad.speed = squad.assigned_speed = squad.collision_speed = zero;
    member.speed = member.assigned_speed = member.collision_speed = zero;
    member.stop_velocity = member.transition_frame = member.walker.cursor = member.walker.move_step = zero;
    member.walker.variant = 0;
    member.walker.pivot = {};
    member.state = LandWalkState::stopped;
    static_cast<void>(turn_in_place(index, point, turret_yaw_degrees));
}

bool LandMovingMember::flying() const noexcept {
    return core::iequals(source.locomotor, "FLYING_LOCOMOTOR");
}

const LandMovingMember* LandMovement::single_flyer(std::size_t index) const {
    if (!single_body(index) || state_.squads[index].generic_team || state_.squads[index].has_formation) return nullptr;
    const auto& member = state_.members[squad_members_[index].front()];
    return member.flying() ? &member : nullptr;
}

bool LandMovement::drop_order(std::size_t index, bool replaced, bool anchor_flight) {
    if (index >= state_.squads.size()) return false;
    if (state_.squads[index].order == LandMoveOrder::idle) state_.squads[index].turning = false;
    state_.squads[index].order = LandMoveOrder::dropped;
    for (auto i : squad_members_[index]) {
        auto& member = state_.members[i];
        member.walker.turn_only = false;
        if (anchor_flight && member.flying()) {
            state_.squads[index].position = member.position;
            state_.squads[index].facing = member.facing;
            member.terrain_target = {};
        }
        if (member.strafe_leg != LandStrafeLeg::none) {
            member.strafe_leg = {};
            member.strafe_height = {};
            member.strafe_length = {};
            member.terrain_target = {};
        }
    }
    if (!replaced || state_.squads[index].temporary_first) invalidate_contacts(index);
    auto& s = state_.squads[index];
    if (s.generic_team) {
        s.path = {}; s.next_node = 0;
        for (const auto member : squad_members_[index]) state_.members[member].next_node = 0;
    }
    return true;
}
namespace {
std::optional<std::vector<Vec2>> mapped_rows(const LandMovingSquad& squad, Vec2 axis,
    std::span<const LandMovingMember> members, std::span<const std::size_t> indices, Fixed spacing) {
    Arithmetic a;
    const auto lateral = side(axis);
    std::vector<LandRowsInput> inputs;
    inputs.reserve(indices.size());
    for (const auto index : indices) {
        const auto& m = members[index];
        const auto offset = a.sub(m.position, squad.position);
        inputs.push_back({m.object, dot(a, offset, axis), dot(a, offset, lateral), m.hard_x, m.hard_y, a.mul(m.gap, spacing)});
    }
    return a.valid ? land_rows_layout(inputs) : std::nullopt;
}
}

bool LandMovement::rebuild_rows(std::size_t index, Fixed spacing) {
    if (index >= state_.squads.size() || spacing <= zero) return false;
    auto& squad = state_.squads[index];
    const auto& indices = squad_members_[index];
    if (!squad.has_formation || squad.generic_team || indices.size() < 2) return true;
    for (const auto i : indices) if (state_.members[i].hard_y <= zero) return true;
    const auto slots = mapped_rows(squad, forward(squad.facing), state_.members, indices, spacing);
    if (!slots) return false;
    Arithmetic a;
    Fixed rear;
    for (const auto slot : *slots) rear = std::max(rear, a.sub(zero, slot.x));
    if (!a.valid) return false;
    for (std::size_t k = 0; k < indices.size(); ++k) state_.members[indices[k]].slot = (*slots)[k];
    squad.rear_extent = rear;
    squad.has_mapped = false;
    // Allow passive slot recovery without issuing a move or interrupting an existing route.
    if (squad.order == LandMoveOrder::idle) squad.order = LandMoveOrder::reached;
    return true;
}

bool LandMovement::set_formation(std::size_t index, EntityId lead, Vec2 slot) {
    if (index >= state_.squads.size()) return false;
    state_.squads[index].formation = lead; state_.squads[index].formation_slot = lead ? slot : Vec2{};
    return true;
}
bool LandMovement::builder_locked(const std::size_t squad) const noexcept {
    if (squad >= squad_members_.size() || state_.squads[squad].has_formation
        || state_.squads[squad].generic_team || squad_members_[squad].size() != 1) return false;
    const auto& member = state_.members[squad_members_[squad].front()];
    return member.gates.animation_prevents_movement && member.state >= LandWalkState::deploying;
}

// LDA-01..03. One writer per member, before parent and body motion proposals.
// A route can change direction or disappear without owning the playback clock.
void LandMovement::advance_automatic(std::size_t index, const LandFireDeployment& policy) {
    auto& m = state_.members[index];
    const auto& s = state_.squads[m.squad];
    m.deployed_walk_speed = {};
    if (!policy.clocks) return;
    const auto& clocks = *policy.clocks;
    const auto& path = s.temporary_first ? s.temporary_path : s.path;
    bool travel = active(s.order) && !path.nodes.empty() && state_.tick >= s.following_start;
    if (travel && (m.state == LandWalkState::deployed || m.state == LandWalkState::deploying)
        && path.length < policy.walk_distance && policy.walk_speed > zero) {
        if (m.state == LandWalkState::deployed) m.deployed_walk_speed = policy.walk_speed;
        travel = false;
    }
    const bool opening = m.state == LandWalkState::deploying;
    const bool closing = m.state == LandWalkState::undeploying;
    const bool deployed = m.state == LandWalkState::deployed;
    if (!opening && !closing && !deployed && (travel || m.speed > zero)) return;
    const auto last = [](const LandDeploymentClip& clip) {
        return Fixed::from_raw(static_cast<std::int64_t>(clip.stored_frames - 2) * Fixed::scale);
    };
    const auto& clip = travel ? clocks.undeploy : clocks.deploy;
    const auto end = last(clip);
    const bool reverse = (travel && opening) || (!travel && closing);
    if (reverse) {
        // The pack request already accounts for this visit's animation step.
        const auto previous = last(opening ? clocks.deploy : clocks.undeploy);
        const auto remaining = previous.raw() - (travel ? m.deployment_frame.raw() + clocks.rate.raw()
                                                         : m.deployment_frame.raw() / Fixed::scale * Fixed::scale);
        m.deployment_frame = Fixed::from_raw(std::clamp(remaining / Fixed::scale * Fixed::scale,
            std::int64_t{0}, end.raw()));
    } else if (opening || closing || (deployed && !travel)) {
        Fixed effective;
        if (!math::try_multiply(clip.fps, clocks.rate, effective)) return;
        const auto step = std::max<std::int64_t>(1, effective.raw() / logical_frames_per_second);
        m.deployment_frame = Fixed::from_raw(m.deployment_frame.raw() + std::min(step, end.raw() - m.deployment_frame.raw()));
    } else {
        m.deployment_frame = {};
    }
    const bool ready = end.raw() - m.deployment_frame.raw() <= clocks.rate.raw();
    m.gates.deployment_almost_finished = ready && !travel;
    if (travel) {
        m.state = ready ? LandWalkState::stopped : LandWalkState::undeploying;
        if (ready) m.deployment_frame = {};
    } else {
        m.state = ready ? LandWalkState::deployed : LandWalkState::deploying;
    }
    if (m.deployed_walk_speed == zero) m.speed = m.stop_velocity = zero;
}

void LandMovement::begin_builder_transition(const std::size_t squad, const bool deploying) {
    if (squad >= squad_members_.size() || state_.squads[squad].has_formation
        || state_.squads[squad].generic_team || squad_members_[squad].size() != 1) return;
    // The command already dropped this order. A retained path, turn or residual
    // speed must not resume when the last UNDEPLOY visit releases the lock.
    auto& parent = state_.squads[squad];
    parent.path = {}; parent.next_node = 0; parent.turning = false; parent.awaiting_splice = false;
    parent.yielding_to = 0; parent.blocker_progress = 0;
    parent.speed = {}; parent.assigned_speed = {}; parent.collision_speed = {};
    auto& member = state_.members[squad_members_[squad].front()];
    member.walker.cursor = member.walker.move_step = {}; member.walker.variant = 0; member.walker.pivot = {}; member.walker.turn_only = false;
    member.next_node = 0; member.transition_frame = {}; member.deployment_frame = {};
    member.speed = {}; member.stop_velocity = {}; member.assigned_speed = {}; member.collision_speed = {};
    member.state = deploying ? LandWalkState::deploying : LandWalkState::undeploying;
    member.gates.animation_prevents_movement = true;
    member.gates.deployment_almost_finished = false;
}

void LandMovement::advance_builder(const std::size_t index, const bool first_visit,
    const std::uint64_t almost, const std::uint64_t held) {
    if (index >= state_.members.size() || almost > held
        || held > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() / Fixed::scale)) return;
    auto& member = state_.members[index];
    if (!member.gates.turret_aligned || !builder_locked(member.squad)) return;
    // Integral logical frames in Q24. Never integrate a rounded clip increment.
    auto elapsed = static_cast<std::uint64_t>(member.deployment_frame.raw() / Fixed::scale);
    if (!first_visit && elapsed < held) ++elapsed;
    member.deployment_frame = Fixed::from_raw(static_cast<std::int64_t>(elapsed) * Fixed::scale);
    member.gates.deployment_almost_finished = elapsed >= almost;
    if (!member.gates.deployment_almost_finished) return;
    if (member.state == LandWalkState::undeploying) {
        member.state = LandWalkState::stopped;
        member.deployment_frame = {};
        member.gates.animation_prevents_movement = false;
        member.gates.deployment_almost_finished = false;
    } else member.state = LandWalkState::deployed;
}

void LandMovement::bind_fleeing(Checkpoint& state, const Fixed factor) {
    const auto flees = [&](const LandMovingSquad& squad) {
        return squad.temporary_first && std::any_of(state.contacts.begin(), state.contacts.end(), [&](const auto& row) {
            return row.state == LandContactState::fleeing && row.first == squad.temporary_first && row.second == squad.temporary_second;
        });
    };
    for (auto& squad : state.squads) {
        const auto previous = squad.speed_limit();
        squad.fleeing = flees(squad) ? factor : one;
        // As for a withdrawn cap: the end of the run may not leave a speed above the limit at the save boundary.
        if (squad.speed_limit() < previous) squad.speed = std::min(squad.speed, squad.speed_limit());
    }
    for (auto& member : state.members) if (member.squad < state.squads.size()) {
        const auto previous = member.speed_limit();
        member.fleeing = state.squads[member.squad].fleeing;
        if (member.speed_limit() < previous) member.speed = std::min(member.speed, member.speed_limit());
    }
}

void LandMovement::set_fleeing_speed(const Fixed factor) {
    if (factor == fleeing_speed_) return;
    fleeing_speed_ = factor;
    bind_fleeing(state_, factor);
}

void LandMovement::face_crusher(EntityId object, Fixed facing) {
    auto member = std::lower_bound(state_.members.begin(), state_.members.end(), object,
        [](const auto& row, EntityId id) { return row.object < id; });
    if (member == state_.members.end() || member->object != object) return;
    if (member->profile.secondary_angle > zero) member->secondary_facing = facing;
    else member->facing = facing;
}

void LandMovement::face(EntityId object, Fixed facing) {
    const auto member = std::lower_bound(state_.members.begin(), state_.members.end(), object,
        [](const auto& row, EntityId id) { return row.object < id; });
    if (member == state_.members.end() || member->object != object) return;
    member->facing = facing;
    if (single_body(member->squad)) state_.squads[member->squad].facing = facing;
}

std::optional<Vec2> LandMovement::release_rider(EntityId object, Vec2 start, Vec2 end) {
    auto member = std::lower_bound(state_.members.begin(), state_.members.end(), object,
        [](const auto& row, EntityId id) { return row.object < id; });
    if (member == state_.members.end() || member->object != object) return std::nullopt;
    Arithmetic a;
    const auto axis = forward(member->facing);
    const auto delta = a.sub(end, start);
    const auto offset = a.sub(a.mul(side(axis), delta.x), a.mul(axis, delta.y));
    const auto point = a.add(member->position, offset);
    if (!a.valid) return std::nullopt;
    member->position = point;
    return point;
}

void LandMovement::lower_hover(const EntityId object) noexcept {
    for (auto& m : state_.members)
        if (m.hover > zero && (m.object == object || state_.squads[m.squad].object == object)) m.settling = true;
}

bool LandMovement::service_hover(const std::size_t index, const Fixed height, const Fixed seconds) noexcept {
    auto& m = state_.members[index];
    const bool standing = !m.settling && (m.hover >= height || m.hover == zero);
    if (standing) {
        if (m.hover >= height) return false;
        // The first move raises it. A squad that still turns towards its path does that on the ground.
        const auto& s = state_.squads[m.squad];
        if (!active(s.order) || state_.tick < s.following_start || s.turning) return false;
    }
    Fixed step;
    if (!math::try_multiply(m.speed_limit(), seconds, step) || step <= zero) return true;
    if (m.settling) {
        m.hover = m.hover > step ? Fixed::from_raw(m.hover.raw() - step.raw()) : zero;
        m.settling = m.hover > zero;
    } else m.hover = Fixed::from_raw(std::min(height.raw(), m.hover.raw() + step.raw()));
    return true;
}
bool LandMovement::set_gates(EntityId object, LandMotionGates gates) {
    for (auto& m : state_.members) if (m.object == object) { m.gates = gates; return true; }
    return false;
}
bool LandMovement::set_walk_state(EntityId object, LandWalkState state) {
    if (state > LandWalkState::undeploying) return false;
    for (auto& m : state_.members) if (m.object == object) { m.state = state; return true; }
    return false;
}
bool LandMovement::set_animation_progress(EntityId object, Fixed transition, Fixed deployment) {
    if (transition < zero || deployment < zero) return false;
    for (auto& m : state_.members) if (m.object == object) {
        m.transition_frame = transition; m.deployment_frame = deployment; return true;
    }
    return false;
}

namespace {
struct FlightPose { Vec2 position; Fixed facing; Vec2 terrain_target; };

// LR6-18. In free space each turn follows the circle at the current
// speed and yaw rate. Split the frame at the tangent to the straight leg.
Vec2 flight_step(Arithmetic& a, FlightPose& pose, Fixed stride, Fixed budget) {
    const auto axis = forward(pose.facing);
    const auto to = a.sub(pose.terrain_target, pose.position);
    const auto lateral = dot(a, side(axis), to);
    const auto along = dot(a, axis, to);
    const auto radians = a.mul(budget, land_turn_radians);
    if (radians <= land_corner_resolution || to == Vec2{}
        || (along > zero && absolute(lateral) <= land_corner_resolution)) return a.mul(axis, stride);
    auto radius = a.div(stride, radians);
    const auto distance = a.length(to);
    // A close point behind the aircraft or inside the turning circle
    // needs a smaller planning speed. Leave ten percent of a diameter.
    const auto inward = lateral < zero ? a.sub(zero, lateral) : lateral;
    if ((along < zero && distance < a.mul(land_double, radius))
        || a.length(Vec2{along, a.sub(inward, radius)}) < radius) {
        radius = std::max(a.div(radius, ten), a.mul(distance, Fixed::from_ratio(9, 20).value()));
        stride = a.mul(radius, radians);
    }
    auto turn = budget;
    if (along > zero) {
        // The chord to the tangent subtends half the swept angle.
        // Solve in the incoming frame to avoid squaring world positions.
        const auto across = a.sub(inward, radius);
        const auto centre_distance = a.length(Vec2{along, across});
        if (centre_distance > radius) {
            const auto ratio = a.div(radius, centre_distance);
            Fixed cosine;
            if (!math::try_sqrt(a.sub(one, a.mul(ratio, ratio)), cosine)) a.valid = false;
            const auto bearing = math::atan2_turn(across, along);
            const auto opening = math::atan2_turn(ratio, cosine);
            if (!bearing || !opening) a.valid = false;
            else turn = std::clamp(a.add(bearing.value(), opening.value()), zero, budget);
        }
    }
    const auto sweep = lateral < zero ? a.sub(zero, turn) : turn;
    const auto half = a.div(sweep, land_double);
    const auto chord = a.mul(a.mul(land_double, radius), absolute(math::sin_turn(half)));
    const auto arc = a.mul(forward(a.add(pose.facing, half)), chord);
    pose.facing = math::wrap_turn(a.add(pose.facing, sweep));
    const auto straight = a.mul(stride, a.div(a.sub(budget, turn), budget));
    return a.add(arc, a.mul(forward(pose.facing), straight));
}

bool advance_flight(const LandTerrain& terrain, const LandMovingMember& m, const LandMovingSquad& s,
                    FlightPose& p, Fixed seconds, Fixed stride, Fixed flight_expansion, std::uint64_t tick,
                    const LandAttackRun* attack, bool braking) {
    Arithmetic a;
    const auto axis = forward(s.facing);
    const Vec2 base = a.add(s.position, a.add(a.mul(axis, m.slot.x), a.mul(side(axis), m.slot.y)));
    const auto to_base = a.sub(base, p.position);
    const auto budget = a.mul(m.profile.turn_rate, seconds);
    // LR6-18. Each leg retains its destination until arrival. A new
    // recovery draw is keyed by the object and the tick of that arrival.
    bool coast = braking;
    if (attack) {
        // MV-13. Finish the speed change before the first turn.
        coast = attack->turn_back || attack->speed != m.speed;
        const auto& goal = attack->destination;
        p.terrain_target = {goal.x, goal.y};
    } else if (p.terrain_target != Vec2{} && a.length(a.sub(p.terrain_target, p.position)) < stride) {
        // The first frame beyond the last node advances at incoming speed.
        p.terrain_target = {};
        coast = true;
    } else if (p.terrain_target == Vec2{}) {
        // The replacement order is issued while flying forward for one frame.
        coast = true;
        const auto radius = a.mul(flight_expansion, Fixed::from_ratio(11, 10).value());
        auto direction = a.mul(forward(p.facing), Fixed::from_raw(-Fixed::scale));
        if (to_base != Vec2{} && a.length(to_base) >= a.mul(radius, Fixed::from_ratio(3, 10).value())) {
            std::uint64_t key = (static_cast<std::uint64_t>(m.object) * 0x9E3779B97F4A7C15ULL)
                ^ (tick * 0xC2B2AE3D27D4EB4FULL);
            key ^= key >> 29; key *= 0xBF58476D1CE4E5B9ULL; key ^= key >> 32;
            const auto offset = Fixed::from_raw(static_cast<std::int64_t>(key % (Fixed::scale / 2 + 1)) - Fixed::scale / 4);
            const auto bearing = math::atan2_turn(to_base.y, to_base.x);
            if (!bearing) return false;
            direction = forward(a.add(bearing.value(), offset));
        }
        p.terrain_target = a.add(base, a.mul(direction, radius));
    }
    const auto delta = coast ? a.mul(forward(p.facing), stride) : flight_step(a, p, stride, budget);
    const auto next = a.add(p.position, delta);
    if (terrain.height_at(next.x, next.y)) p.position = next; // off the map: turn without advancing
    return a.valid;
}

// LR6-18. Use the original distance to the planned XY endpoint for
// both moves and attack legs. The timed planner reserves room for a speed
// change at both ends and a turn. Shorter paths bypass this search.
Fixed flight_move_limit(const LandMovingMember& member, Fixed length) {
    auto speed = member.speed_limit();
    const auto acceleration = member.profile.acceleration;
    if (length < Fixed::from_raw(40 * Fixed::scale) || acceleration <= zero || member.profile.turn_rate <= zero)
        return speed;
    Arithmetic a;
    const auto omega = a.mul(member.profile.turn_rate, land_turn_radians);
    const auto minimum = a.div(speed, ten);
    const auto reduction = Fixed::from_ratio(9, 10).value();
    while (speed > minimum) {
        const auto reach = a.add(a.mul(speed, a.div(speed, acceleration)), a.div(speed, omega));
        if (!a.valid) return member.speed_limit();
        if (reach <= length) break;
        const auto slower = a.mul(speed, reduction);
        if (slower >= speed) break;
        speed = slower;
    }
    return speed;
}

std::optional<LandFlightStep> flight_ramp(const LandMovingMember& member, Fixed speed, Fixed target) {
    Arithmetic a;
    constexpr auto fps = Fixed::from_raw(logical_frames_per_second * Fixed::scale);
    const bool braking = speed > target;
    const auto rate = braking ? member.profile.deceleration : member.profile.acceleration;
    const auto increment = a.div(rate, fps);
    const auto next = increment <= zero ? target : braking ? std::max(target, a.sub(speed, increment))
                                                         : std::min(target, a.add(speed, increment));
    auto distance = a.div(next, fps);
    if (increment > zero && next != speed) {
        // MV-13. Integrate the ramp, then cruise for the remainder of the frame.
        const auto change = braking ? a.sub(speed, next) : a.sub(next, speed);
        const auto fraction = a.div(change, increment);
        const auto offset = a.div(a.mul(change, fraction), a.mul(land_double, fps));
        distance = braking ? a.add(distance, offset) : a.sub(distance, offset);
    }
    if (!a.valid) return std::nullopt;
    return LandFlightStep{next, distance};
}

std::optional<LandFlightStep> recovery_step(const LandMovingMember& member, Fixed speed, Fixed stride, bool new_path) {
    Arithmetic a;
    constexpr auto fps = Fixed::from_raw(logical_frames_per_second * Fixed::scale);
    const auto cruise = std::min(member.speed_limit(), a.mul(stride, fps));
    if (!a.valid) return std::nullopt;
    if (speed <= cruise) return LandFlightStep{cruise, stride};
    // LR6-18. The path request still flies forward at incoming speed. The
    // replacement path slows the craft to its minimum before the first turn.
    return flight_ramp(member, speed, new_path ? speed : cruise);
}
}

std::optional<LandFlightStep> land_flight_step(const LandMovingMember& member, Fixed speed, Fixed path_length) {
    return flight_ramp(member, speed, flight_move_limit(member, path_length));
}

// LR6-15. The forecast must see the same straight departure and tangent as
// the moving aircraft. End the tracked segment at the committed waypoint.
bool LandMovement::predict_approach(const LandMovingMember& member, std::span<Vec2> samples) {
    Arithmetic a;
    FlightPose pose{member.position, member.facing, member.terrain_target};
    auto speed = member.speed;
    const auto limit = flight_move_limit(member, member.strafe_length);
    const auto budget = a.mul(member.profile.turn_rate, Fixed::from_ratio(1, logical_frames_per_second).value());
    for (auto& sample : samples) {
        const auto step = flight_ramp(member, speed, limit);
        if (!step) return false;
        if (a.length(a.sub(pose.terrain_target, pose.position)) <= step->distance) {
            std::fill(&sample, samples.data() + samples.size(), pose.terrain_target);
            break;
        }
        const auto delta = step->speed != speed ? a.mul(forward(pose.facing), step->distance)
                                               : flight_step(a, pose, step->distance, budget);
        sample = pose.position = a.add(pose.position, delta);
        speed = step->speed;
    }
    return a.valid;
}

// LR6-15. Forecast from the committed pose. Crossing a recovery waypoint
// inside the horizon uses the same keyed decision as the future movement tick.
bool LandMovement::predict_recovery(const LandTerrain& terrain, const LandMovingMember& member,
                                    Fixed stride, Fixed expansion, std::span<Vec2> samples) const {
    const auto& squad = state_.squads[member.squad];
    const auto seconds = Fixed::from_ratio(1, logical_frames_per_second).value();
    FlightPose pose{member.position, member.facing, member.terrain_target};
    auto tick = state_.tick;
    auto speed = member.speed;
    for (auto& sample : samples) {
        const auto step = recovery_step(member, speed, stride, pose.terrain_target == Vec2{});
        if (!step || !advance_flight(terrain, member, squad, pose, seconds, step->distance, expansion, tick++,
                nullptr, step->speed < speed)) return false;
        speed = step->speed;
        sample = pose.position;
    }
    return true;
}

core::Result<void> LandMovement::step(LandOccupancy& grid, const PartitionExecutor& executor, Fixed seconds,
    const bool defer_occupancy, const std::span<const std::optional<Fixed>> formation_speeds,
    const std::span<const Fixed> loiter_steps, const std::span<const std::optional<LandAttackRun>> attack_runs,
    const RowSpacing* row_spacing, const Fixed flight_expansion,
    const std::span<const std::optional<Fixed>> aim_headings, const std::span<const EntityId> left_behind,
    const LandFormationSettings* formation, const std::span<const Fixed> point_clips) {
    const auto overflow = [] { return core::Result<void>::failure(core::Diagnostic{
        std::string(math::diagnostic_codes::overflow), core::Severity::error,
        "Land movement arithmetic is outside fixed-point range.", {}, {}, {}, {}}); };
    if (seconds <= zero || (!formation_speeds.empty() && formation_speeds.size() != state_.squads.size())
        || (!point_clips.empty() && point_clips.size() != state_.squads.size())
        || (!aim_headings.empty() && aim_headings.size() != state_.members.size())
        || (!loiter_steps.empty() && loiter_steps.size() != state_.members.size())
        || (!attack_runs.empty() && attack_runs.size() != loiter_steps.size())) return overflow();
    refresh_bodies();
    for (const auto& body : bodies_) if (!body.valid) return overflow();
    const auto bodies = bodies_.size();
    // Contact adjacency (CSR over body indices): the proposal phases and the pair guard visit only the rows that touch
    // a body instead of every retained row. Built here, in the ordered pre-pass, from the committed rows.
    {
        adjacency_offset_.assign(bodies + 1, 0);
        for (const auto& contact : state_.contacts) {
            const auto first = body_index(contact.first);
            if (first < bodies) ++adjacency_offset_[first + 1];
            if (contact.second) {
                const auto second = body_index(contact.second);
                if (second < bodies) ++adjacency_offset_[second + 1];
            }
        }
        for (std::size_t i = 0; i < bodies; ++i) adjacency_offset_[i + 1] += adjacency_offset_[i];
        adjacency_row_.resize(adjacency_offset_[bodies]);
        adjacency_cursor_.assign(adjacency_offset_.begin(), adjacency_offset_.end() - 1);
        for (std::size_t row = 0; row < state_.contacts.size(); ++row) {
            const auto& contact = state_.contacts[row];
            const auto first = body_index(contact.first);
            if (first < bodies) adjacency_row_[adjacency_cursor_[first]++] = static_cast<std::uint32_t>(row);
            if (contact.second) {
                const auto second = body_index(contact.second);
                if (second < bodies) adjacency_row_[adjacency_cursor_[second]++] = static_cast<std::uint32_t>(row);
            }
        }
    }
    // WLPA-59/83: a soldier steers only while its container holds a contact in the right state: repulse for a moving
    // pair, any state for a moving/stopped pair, none for a follower pair, none in passive recovery (a squad whose
    // order is not active). Against a squad the peers are the other squad's soldiers, one by one; against any other
    // body the one body. A generic-team member steers only as a soft body (a hero or a bike).
    for (auto& peers : body_peers_) peers.clear();
    if (straggler_repulsion_) for (std::size_t b = 0; b < bodies; ++b) {
        const auto& body = bodies_[b];
        if (!body.active || ((body.generic || body.single) && !soft_group(body.group))) continue;
        for (auto k = adjacency_offset_[b]; k < adjacency_offset_[b + 1]; ++k) {
            const auto& contact = state_.contacts[adjacency_row_[k]];
            if (contact.second == 0) continue;
            // WLPA-97: a pair that took the terminal no_action rung steers like a repulsion row while it passes.
            const bool qualifies = contact.kind == LandContactKind::moving_stopped
                ? contact.state != LandContactState::resolved && contact.state != LandContactState::follower_speed
                    && contact.state != LandContactState::same_direction_speed
                : contact.kind == LandContactKind::moving_moving
                    && (contact.state == LandContactState::repulsion || contact.state == LandContactState::no_action);
            if (!qualifies) continue;
            const auto other = body_index(contact.first == body.object ? contact.second : contact.first);
            if (other >= bodies) continue;
            const auto& peer = bodies_[other];
            if (peer.pad) continue; // LE-OCCUPY: soldiers steer apart from soft bodies; a pad is never a steering peer
            if (peer.container) for (const auto member : squad_members_[peer.squad]) body_peers_[b].push_back(member);
            else body_peers_[b].push_back(peer.member);
        }
    }
    // The two barriers use the same named phase. Squads produce immutable parent inputs first;
    // members then propose into disjoint slots, independently of worker traversal order.
    struct Context { LandOccupancy& grid; Fixed seconds; bool generic_pass{}; std::span<const std::optional<Fixed>> formation_speeds, aim_headings;
        const RowSpacing* spacing{}; const LandFormationSettings* formation{}; bool indexed{}; std::span<const EntityId> left_behind;
        std::span<const Fixed> point_clips, loiter_steps;
        [[nodiscard]] Fixed point_clip(std::size_t squad) const { return point_clips.empty() ? zero : point_clips[squad]; }
        [[nodiscard]] bool left(EntityId id) const { return !left_behind.empty() && std::binary_search(left_behind.begin(), left_behind.end(), id); } };
    Context context{grid, seconds, false, formation_speeds, aim_headings, row_spacing, formation, false, left_behind,
        point_clips, loiter_steps};
    auto run = land_phase(executor, "land-member-proposals", tick_partition_count, [this, &context](std::size_t partition) {
        const auto left = [&](std::size_t member) { return context.left(state_.members[member].object); };
        const auto range = partition_range(partition, state_.squads.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& s = state_.squads[i];
            auto& p = squad_proposals_[i];
            squad_visits_[i] = 0;
            p = {true, s.position, s.facing, zero, s.next_node, s.progress};
            p.temporary_next = s.temporary_next;
            p.turning = s.turning;
            p.straggler_wait_remaining = s.straggler_wait_remaining;
            for (const auto member : squad_members_[i]) staged_straggler_lag_[member] = state_.members[member].straggler_best_lag;
            p.has_mapped = s.has_mapped; p.mapped_axis = s.mapped_axis; p.rear_extent = s.rear_extent;
            const bool stationary_turn = s.order == LandMoveOrder::idle && s.turning;
            if ((!stationary_turn && !active(s.order)) || state_.tick < s.following_start) continue;
            // LR11-41: the members that still move with the squad. Without any the container stays where it is.
            std::vector<std::size_t> kept;
            const auto* roster = &squad_members_[i];
            if (std::any_of(roster->begin(), roster->end(), left)) {
                for (const auto member : *roster) {
                    if (left(member)) staged_straggler_lag_[member] = Fixed::from_raw(-1);
                    else kept.push_back(member);
                }
                if (kept.empty()) { p.start_admitted = false; continue; }
                roster = &kept;
            }
            // LC-83: start admission combines member gates. No parent displacement or
            // type-speed cap is integrated for this dispatch; members own ordinary motion.
            if (s.generic_team) {
                for (const auto member : *roster) {
                    const auto& m = state_.members[member];
                    if ((m.state == LandWalkState::stopped || m.state == LandWalkState::starting)
                        && (m.gates.animation_prevents_movement
                            || (m.profile.walk_transition && !start_gate_open(m) && !accelerates_during_start(m)))) p.start_admitted = false;
                }
                continue;
            }
            Arithmetic a;
            // LR6-18. A single aircraft follows an airborne turn and tangent
            // to the assigned endpoint, including when a move replaces a pass.
            // It has no ground pivot, corner brakes or final braking step.
            if (!context.loiter_steps.empty() && squad_members_[i].size() == 1 && context.loiter_steps[roster->front()] > zero
                && !stationary_turn && !s.temporary_first && !s.path.nodes.empty()) {
                const auto& m = state_.members[roster->front()];
                p.airborne = true;
                p.turning = false;
                p.position = m.position;
                p.facing = m.facing;
                if (m.gates.animation_prevents_movement) continue;
                const auto step = land_flight_step(m, m.speed, s.path.length);
                if (!step) { p.valid = false; continue; }
                const auto stride = step->distance;
                const auto destination = s.path.nodes.back();
                FlightPose pose{m.position, m.facing, destination};
                const auto remaining = a.length(a.sub(destination, m.position));
                const auto delta = remaining <= stride || step->speed != m.speed ? a.mul(forward(m.facing), stride)
                    : flight_step(a, pose, stride, a.mul(m.profile.turn_rate, context.seconds));
                const auto next = a.add(m.position, delta);
                if (context.grid.terrain().height_at(next.x, next.y)) p.position = next;
                p.facing = pose.facing;
                p.speed = step->speed;
                if (p.position != m.position) ++p.progress;
                if (remaining <= stride) p.next_node = s.path.nodes.size();
                p.valid = a.valid;
                continue;
            }
            if (p.turning) {
                // WLPA-68: the squad rotates at its slowest member turn rate with no translation,
                // then returns to moving once the first segment heading is met.
                // install_path only sets the flag for a non-empty squad whose members all turn at a positive rate.
                Fixed rate;
                bool first = true;
                for (const auto member : *roster) {
                    const auto& body = state_.members[member];
                    const auto r = body.walker.pivot_rate > zero ? body.walker.pivot_rate : body.profile.turn_rate;
                    if (first || r < rate) rate = r;
                    first = false;
                }
                const auto budget = pivot_budget(a.mul(rate, context.seconds), rate);
                std::optional<Fixed> target;
                if (stationary_turn) target = s.turn_start_heading;
                for (auto n = s.next_node; n < s.path.nodes.size() && !target; ++n) {
                    const auto delta = a.sub(s.path.nodes[n], s.position);
                    if (delta.x == zero && delta.y == zero) continue;
                    const auto heading = math::atan2_turn(delta.y, delta.x);
                    if (!heading) { a.valid = false; break; }
                    target = heading.value();
                }
                if (target) {
                    const auto yaw = math::wrap_turn(a.sub(*target, s.facing));
                    if (!s.has_formation && squad_members_[i].size() == 1) {
                        const auto& body = state_.members[squad_members_[i].front()];
                        const auto& walker = body.walker;
                        // A point order has no outgoing path. Let the moving stride plant
                        // before the opening, and use one ordinary increment for fine aim.
                        if (stationary_turn && (body.speed > zero || walker.variant)) {
                            // WLAB-35: the old path is gone, but the outgoing stride
                            // still proposes a real step for the terrain and pair sweeps.
                            if (point_stride(body)) {
                                // The boundary sampled on admission belongs to the old leg.
                                // Keep an existing stop, but start a new one only at the
                                // next crossing, even on the first frame out of the start clip.
                                const bool admission = state_.tick == s.following_start;
                                p.braking_to_stop = walker.variant || (!admission && at_stop_region(body));
                                p.assigned_speed = point_stride_speed(a, body, context.seconds, admission, p.braking_to_stop);
                                const auto travel = a.mul(p.assigned_speed, context.seconds);
                                if (travel > zero) {
                                    const auto next = walker_step(a, body.position, a.mul(forward(body.facing), travel),
                                        travel, walker, p.braking_to_stop);
                                    if (a.valid && land_segment_admitted(context.grid, body.position, next, body.profile.radius, body.mask,
                                            body.profile.occupation_width)) {
                                        p.position = next;
                                        p.speed = p.assigned_speed;
                                        if (next != body.position) ++p.progress;
                                    } else {
                                        p.terrain_blocked = true;
                                        p.terrain_target = next;
                                    }
                                }
                            }
                            p.valid = a.valid;
                            continue;
                        }
                        if (walker.pivot.clip || (pivot_available(walker, yaw > zero)
                            && (!stationary_turn || absolute(yaw) > budget))) {
                            // The hold is set only around this step, so the order itself could not see it.
                            if (held_in_stop_clip(body)) {
                                p.valid = a.valid;
                                continue;
                            }
                            const auto corner = s.next_node ? s.next_node - 1 : 0;
                            const auto limits = turn_limits(i);
                            // LC-31: a turn towards a target ends inside the same tolerance, from any bearing.
                            const auto deadband = !stationary_turn && (walker.turn_only
                                || path_corner_fraction(s.path.nodes, corner, s.turn_start_heading, limits) > zero)
                                ? std::max(budget, std::min(limits.close_enough, Fixed::from_ratio(10, 360).value())) : budget;
                            // Spend the outgoing step before choosing the next clip. The
                            // opening hands off one stopped increment, then each full,
                            // half or quarter step owns exactly its authored tick count.
                            const auto& prior = walker.pivot;
                            const bool same_side = (yaw > zero) == (prior.clip <= pivot_side_count);
                            const auto advance = same_side && prior.rate > zero
                                ? pivot_budget(a.mul(prior.rate, context.seconds), prior.rate) : zero;
                            const auto delta = std::clamp(yaw, a.sub(zero, advance), advance);
                            p.pivot = pivot_step(a, walker, a.sub(yaw, delta), deadband, budget);
                            const bool opening = prior.clip == 1 || prior.clip == 6;
                            // A redirected step exits on its last pose. The extra yaw
                            // increment at the normal handoff belongs to the old order.
                            const bool interrupted = prior.exit_after_step && (p.pivot.clip != prior.clip
                                || p.pivot.elapsed == walker.pivot_ticks[prior.clip - 1U]);
                            const auto change = interrupted ? zero : opening && p.pivot.rate > zero
                                ? std::clamp(yaw, a.sub(zero, budget), budget) : delta;
                            p.facing = math::wrap_turn(a.add(s.facing, change));
                            if (p.pivot.clip) {
                                ++p.progress;
                                p.valid = a.valid;
                                continue;
                            }
                            // LC-31 supplies a heading marker only. Leave its
                            // position intact for the chase planner's next visit.
                            p.turning = false;
                            if (walker.turn_only) {
                                p.start_admitted = false;
                                p.valid = a.valid;
                                continue;
                            }
                        }
                    }
                    if (p.turning && absolute(yaw) > budget) {
                        p.facing = math::wrap_turn(a.add(s.facing, std::clamp(yaw, a.sub(zero, budget), budget)));
                        ++p.progress; // a turn in place is progress for the contact deadlock and retry tests (LR3-11)
                        p.valid = a.valid;
                        continue;
                    }
                    if (p.turning) p.facing = *target;
                    // A pivot-only hull can lag behind its primary travel axis.
                    // Once walking it has no yaw budget to finish the turn.
                    if (p.turning && !s.has_formation && squad_members_[i].size() == 1
                        && needs_hull_pivot(state_.members[squad_members_[i].front()], *target)) {
                        p.valid = a.valid;
                        continue;
                    }
                }
                if (p.turning || stationary_turn) {
                    p.turning = false;
                    p.valid = a.valid;
                    continue;
                }
            }
            // LMF-09: the staged cap is computed from the previous committed formation state.
            const auto maximum = s.speed_limit();
            auto speed = context.formation_speeds.empty() || !context.formation_speeds[i]
                ? maximum : *context.formation_speeds[i];
            bool separating_teams = false;
            // WLPA-38: the contact rows belong to the container body; a soldier's own position holds none.
            if (const auto body = body_of_squad_[i]; body != no_body) {
                const auto id = bodies_[body].object;
                for (auto k = adjacency_offset_[body]; k < adjacency_offset_[body + 1]; ++k) {
                    ++squad_visits_[i];
                    const auto& contact = state_.contacts[adjacency_row_[k]];
                    if (contact.state == LandContactState::resolved) continue;
                    if (contact.state == LandContactState::follower_speed || contact.state == LandContactState::offset_exchange) continue;
                    if (s.temporary_first && idle_team_push(contact, bodies_[body])) separating_teams = true;
                    if ((id == contact.first && contact.first_stopped) || (id == contact.second && contact.second_stopped))
                        speed = zero;
                    if (id == contact.first && contact.first_speed_limit) speed = std::min(speed, *contact.first_speed_limit);
                    if (id == contact.second && contact.second_speed_limit) speed = std::min(speed, *contact.second_speed_limit);
                }
            }
            const auto axis = forward(s.facing);
            auto lag_speed = maximum;
            const auto near_hold_speed = a.div(maximum, Fixed::from_raw(land_straggler_near_hold_divisor * Fixed::scale));
            bool straggler_progress = false;
            bool member_gate = false;
            // WLPA-30: slow for the largest excess lag beyond rear extent + code 2.
            for (const auto member : *roster) {
                const auto& m = state_.members[member];
                const auto lag = a.sub(zero, dot(a, a.sub(m.position, s.position), axis));
                const auto excess = a.sub(lag, a.add(s.rear_extent, Fixed::from_raw(2 * Fixed::scale)));
                const auto factor = a.sub(one, std::clamp(a.div(excess, ten), zero, one));
                const auto member_lag_speed = a.mul(maximum, factor);
                if (member_lag_speed < near_hold_speed) {
                    auto& best = staged_straggler_lag_[member];
                    if (best < zero) best = excess;
                    else if (excess < best) { best = excess; straggler_progress = true; }
                } else staged_straggler_lag_[member] = Fixed::from_raw(-1);
                lag_speed = std::min(lag_speed, member_lag_speed);
                // LR13-17/19/21: no parent runs away from a member awaiting an admitted gate.
                if (m.deployed_walk_speed > zero) speed = std::min(speed, m.deployed_walk_speed);
                if (m.gates.animation_prevents_movement || m.state == LandWalkState::deploying
                    || (m.state == LandWalkState::deployed && m.deployed_walk_speed == zero) || m.state == LandWalkState::undeploying
                    || ((m.state == LandWalkState::stopped || m.state == LandWalkState::starting)
                        && m.profile.walk_transition && !start_gate_open(m) && !accelerates_during_start(m))) member_gate = true;
                if (!s.has_formation && speed > m.speed && accelerates_during_start(m))
                    speed = approach(a, m.speed, speed, m.profile, context.seconds);
            }
            // WLPA-93: count only an otherwise movable leader nearly held by lag.
            if (lag_speed < near_hold_speed) {
                if (speed > zero && !member_gate && p.straggler_wait_remaining > 0) {
                    if (straggler_progress) {
                        p.straggler_wait_remaining = land_straggler_wait_visits;
                    } else --p.straggler_wait_remaining;
                }
                if (p.straggler_wait_remaining > 0) speed = zero;
            } else {
                p.straggler_wait_remaining = land_straggler_wait_visits;
                for (const auto member : squad_members_[i]) staged_straggler_lag_[member] = Fixed::from_raw(-1);
                speed = std::min(speed, lag_speed);
            }
            if (member_gate) speed = zero;
            // The speed the deadlock test (LR3-11) reads is the one an object reaches in a single step: a ramp from its last
            // collision-modified speed by the body's acceleration, as a soldier's own speed was. A container held by the pair
            // sweep therefore reads below its acceleration threshold on every visit, and a container moving freely does not.
            // WLPA-90/91: a squad on its own path turns toward each segment at its slowest member's rate while it walks; until
            // its heading is within one frame's turn the speed is capped at the corner's turn speed (a corner with no turn
            // speed stops the walk and turns in place), and the speed never exceeds what brakes to the next corner's turn
            // speed, or to a stop at the path end, at the squad's deceleration. A contact route keeps the plain walk.
            bool steered = false, heading_met = true, swing_out = false, hold_bearing = false;
            const auto speed_before_caps = speed;
            const auto* single = !s.has_formation && squad_members_[i].size() == 1
                ? &state_.members[squad_members_[i].front()] : nullptr;
            const bool stride_stop = single && single->walker.frames[1] && single->speed > zero
                && single->profile.deceleration > zero && !s.temporary_first && !s.awaiting_splice;
            if (stride_stop && context.point_clip(i) > zero && single->speed_limit() > zero
                && (single->state == LandWalkState::starting || single->state == LandWalkState::moving)
                && s.next_node + 1 == s.path.nodes.size() && speed >= single->speed) {
                // WLAB-35. Test the last completed step. Speed and remaining length are
                // post-travel, but the stop rate was read before that step accelerated.
                const auto prior = single->speed == single->speed_limit() ? single->speed
                    : a.sub(single->speed, a.mul(single->profile.acceleration, context.seconds));
                const auto entry = single->stop_velocity > zero ? single->stop_velocity
                    : prior > zero ? prior : single->speed_limit();
                const auto deceleration = walker_deceleration(a, *single, entry);
                const auto remaining_path = a.sub(a.length(a.sub(s.path.nodes.back(), single->position)), context.point_clip(i));
                // Approximate the sampled path endpoint by the centre of a full-speed step.
                const auto half = a.div(a.mul(single->speed_limit(), context.seconds), land_double);
                if (a.sub(remaining_path, half) < stopping_distance(single->speed, deceleration)) {
                    p.point_end = true;
                    // MOVE holds to the next footfall. A start enters its stop immediately.
                    const auto loss = single->state == LandWalkState::starting
                        ? a.mul(walker_deceleration(a, *single, single->speed), context.seconds) : zero;
                    speed = std::max(zero, a.sub(single->speed, loss));
                }
            }
            // Keep the remaining braking step on the same heading after passing the destination.
            if (stride_stop && s.next_node == s.path.nodes.size() && single->walker.variant) {
                p.braking_to_stop = true;
                const auto loss = a.mul(walker_stop_rate(a, *single), context.seconds);
                speed = std::min(speed, std::max(zero, a.sub(single->speed, loss)));
            }
            if (s.temporary_first == 0 && s.next_node < s.path.nodes.size()) {
                const auto limits = turn_limits(i);
                const std::span<const Vec2> nodes{s.path.nodes};
                const bool stride_driven = single && single->walker.frames[1] && single->walker.pivot_rate > zero
                    && single->speed_limit() > zero && !s.awaiting_splice;
                const bool stride = nodes.size() == 2 && stride_driven;
                auto ahead = s.next_node;
                const auto* lane = context.formation;
                // A step can land exactly on the marker before the next stop region.
                while (ahead < nodes.size() && nodes[ahead] == s.position
                    && !(stride_stop && limits.turns && ahead + 1 == nodes.size())) ++ahead;
                if (limits.turns && ahead < nodes.size()) {
                    const auto delta = a.sub(nodes[ahead], s.position);
                    // WLPA-32: a walking turn recovers to the ordered segment.
                    // Pointing at the endpoint instead makes the same lateral
                    // error produce a sharper turn as the walker approaches it.
                    // A routed departure can swing only while its first
                    // waypoint is still ahead along the installed leg.
                    const bool departure = ahead == 1 && stride_driven && limits.walking
                        && (stride || dot(a, delta, a.sub(nodes[1], nodes[0])) > zero);
                    const auto walking_course = (stride || departure) && ahead == 1
                        ? walking_heading(a, nodes.front(), nodes[ahead], s.position, lane) : std::nullopt;
                    auto heading = walking_course ? core::Result<Fixed>::success(*walking_course) : math::atan2_turn(delta.y, delta.x);
                    hold_bearing = stride && walking_course.has_value();
                    const bool final_stride = stride_stop && ahead > 0 && ahead + 1 == nodes.size();
                    const auto approach_left = final_stride
                        ? walker_approach_distance(a.sub(nodes[ahead], nodes[ahead - 1]), delta, s.facing) : land_unlimited;
                    if (final_stride && (approach_left == zero || (single->walker.variant
                        && approach_left <= stopping_distance(limits.maximum_speed, limits.deceleration)))) {
                        // After contact with the braking region, the remaining
                        // distance can be mostly lateral. Do not steer into it.
                        heading = core::Result<Fixed>::success(s.facing);
                        hold_bearing = true;
                    }
                    if (!heading) a.valid = false;
                    else {
                        steered = true;
                        auto budget = a.mul(limits.turn_rate, context.seconds);
                        auto error = math::wrap_turn(a.sub(heading.value(), s.facing));
                        const auto turn_fraction = ahead && absolute(error) > budget
                            ? path_corner_fraction(nodes, ahead - 1, s.turn_start_heading, limits) : one;
                        // A parked walker can leave on either side of the half-turn wrap.
                        // With no resolved lateral offset, start the walking reversal
                        // to the left. Once moving, the stride owns the chosen arc.
                        if (lane && walking_course && single->speed == zero && s.position == nodes.front()
                            && error < Fixed::from_raw(-Fixed::scale / 4) && absolute(error) <= limits.close_enough
                            && absolute(dot(a, delta, side(forward(s.facing)))) <= lane->minimum_side_error)
                            error = absolute(error);
                        if ((stride || departure) && (absolute(error) > zero || hold_bearing)) {
                            // On a replacement beyond the departure cone, run out the stop
                            // along the old heading before planting the first turning foot.
                            const bool plant = (absolute(error) > limits.close_enough || (departure && turn_fraction == zero))
                                && absolute(error) > budget
                                && pivot_available(single->walker, error > zero);
                            if (plant && single->speed == zero) {
                                p.braking_to_stop = single->walker.variant != 0
                                    && (held_in_stop_clip(*single) || !planted_stop(a, *single));
                                p.turning = !p.braking_to_stop;
                                if (p.turning) p.pivot = pivot_step(a, single->walker, error, zero, budget);
                                p.valid = a.valid;
                                continue;
                            }
                            if (plant && single->profile.deceleration > zero) {
                                // The outgoing foot completes its region before the
                                // stop starts. Keep travelling straight until then.
                                p.braking_to_stop = single->walker.variant || at_stop_region(*single);
                                speed = std::min(speed, p.braking_to_stop
                                    ? approach(a, single->speed, zero, single->profile, context.seconds) : single->speed);
                                budget = zero;
                            } else {
                                const auto limit = single->speed_limit();
                                // On the admission sample the old stride still moves
                                // forward. Start the new arc on the following sample.
                                p.finish_leg = hold_bearing && single->speed > zero && state_.tick == s.following_start
                                    && s.position == nodes.front() && single->walker.pivot_ticks[0];

                                // #12441: only a replaced order runs out the old stop. A contact that held the
                                // container for a visit (its speed is zero) also leaves the member stopping.
                                p.redirect_stop = hold_bearing && single->state == LandWalkState::stopping
                                    && s.speed > zero && single->speed > zero && approach_left > stopping_distance(limit, single->profile.deceleration);
                                if (p.redirect_stop && (single->walker.variant || at_stop_region(*single))) {
                                    p.braking_to_stop = true;
                                    speed = zero;
                                }
                                const auto next = approach(a, single->speed, std::min(limit, speed), single->profile, context.seconds);
                                budget = walker_yaw_budget(a, budget, next, *single, p.braking_to_stop);
                                if (p.finish_leg) {
                                    const auto outgoing = math::wrap_turn(a.sub(s.turn_start_heading, s.facing));
                                    p.facing = math::wrap_turn(a.add(s.facing, std::clamp(outgoing, a.sub(zero, budget), budget)));
                                }
                                if (hold_bearing || absolute(error) > budget) speed = next;
                            }
                            p.walking_turn = absolute(error) > budget && (!departure || plant || turn_fraction > zero);
                            p.routed_start = p.walking_turn && !stride;
                            swing_out = p.walking_turn;
                        }
                        const bool launch = single && single->walker.frames[1] && ahead == 1
                            && (single->state == LandWalkState::stopped || single->state == LandWalkState::starting);
                        const bool rolling_start = launch && !stride && !departure && accelerates_during_start(*single);
                        if (rolling_start)
                            budget = walker_yaw_budget(a, budget, speed, *single, p.braking_to_stop);
                        const bool met = absolute(error) <= budget;
                        // LR13-17/24/25. The first MOVE sample owns both the
                        // departure cap and full yaw. Once aligned, continuing
                        // straight is the reference for later corrections.
                        if (departure && absolute(error) < budget && speed > zero && !p.finish_leg && !p.braking_to_stop) {
                            const auto leg = a.sub(nodes[1], nodes[0]);
                            const auto course = math::atan2_turn(leg.y, leg.x);
                            if (course) p.aligned_course = course.value();
                        }
                        if (departure && !met && turn_fraction > zero && stride_stop
                            && (single->state == LandWalkState::moving
                                || (single->state == LandWalkState::starting && start_gate_open(*single)))
                            && !p.finish_leg && !p.braking_to_stop
                            && budget > zero && speed > zero) {
                            const auto target = a.mul(turn_fraction, limits.maximum_speed);
                            const auto loss = a.mul(walker_deceleration(a, *single, single->speed), context.seconds);
                            speed = std::min(speed, std::max(target, a.sub(single->speed, loss)));
                        }
                        if (!met && ahead > 0 && !p.walking_turn) {
                            if (turn_fraction == zero) {
                                // The corner stops the walk: no speed is assigned, and the straggler wait is not spent.
                                p.turning = true; p.assigned_speed = zero;
                                p.straggler_wait_remaining = s.straggler_wait_remaining;
                                p.valid = a.valid; continue;
                            }
                            // WLPA-90: the position stays on the path, so the speed is also scaled by the cosine of the heading
                            // error (zero at a quarter turn or more): the body never runs along the path against its facing.
                            const auto cosine = math::sin_cos_turn(error).cosine;
                            if (rolling_start) {
                                // LR13-17/24. A routed departure spends the step on the
                                // hull bearing. Only a direct walking arc can give its
                                // distance back to the tracker for a return to the leg.
                                p.routed_start = true;
                                swing_out = true;
                            } else if (stride_stop && ahead == 1 && !launch && cosine < zero && s.speed > zero) {
                                // LR13-18/24: steer immediately on a moving redirect. While the
                                // new leg is behind the body, spend the remaining braking step
                                // along the rotating heading without advancing the path tracker.
                                swing_out = true;
                                speed = std::min(speed, approach(a, std::min(s.speed, single->speed),
                                    zero, single->profile, context.seconds));
                            } else if (launch && cosine < zero) {
                                // LR13-17/24: on a reversal the first step follows the turning
                                // body until the new leg is in front. Never advance the tracker
                                // while walking away from its node.
                                swing_out = true;
                                speed = a.mul(speed, absolute(cosine));
                            } else if (launch && single->state == LandWalkState::stopped) {
                                // Externally gated profiles still wait for admission.
                                p.start_admitted = false;
                                speed = zero;
                            } else {
                                speed = std::min(speed, a.mul(a.mul(turn_fraction, limits.maximum_speed), std::max(zero, cosine)));
                            }
                        }
                        const auto onto = a.mul(path_corner_fraction(nodes, ahead, s.turn_start_heading, limits), limits.maximum_speed);
                        if (onto < speed)
                            speed = std::min(speed, brake_cap(onto, limits.deceleration, a.length(delta), context.seconds, limits.maximum_speed));
                        if (!s.awaiting_splice) {
                            const auto deceleration = final_stride ? walker_stop_rate(a, *single) : limits.deceleration;
                            const auto horizon = stopping_distance(limits.maximum_speed, deceleration);
                            const auto left = final_stride ? approach_left : path_length_ahead(nodes, s.position, ahead, horizon);
                            if (left <= horizon) {
                                const auto cap = brake_cap(zero, deceleration, left, context.seconds, limits.maximum_speed);
                                if (final_stride) {
                                    // LR13-18/25. A running MOVE keeps its speed to
                                    // the next footfall, even across the last marker.
                                    if (single->walker.variant || (cap < single->speed && at_stop_region(*single))) {
                                        p.braking_to_stop = true;
                                        swing_out = p.walking_turn = false;
                                        hold_bearing = true;
                                        // The continuous braking distance includes half a step
                                        // that a decrement-before-travel integrator omits. Keep
                                        // entry velocity for this sample if the coast falls short.
                                        const auto half_step = a.div(a.mul(single->speed, context.seconds), land_double);
                                        const auto coast = a.sub(stopping_distance(single->speed, deceleration), half_step);
                                        const auto next_speed = single->walker.variant || left <= coast
                                            ? std::max(zero, a.sub(single->speed, a.mul(deceleration, context.seconds))) : single->speed;
                                        speed = std::min(speed, next_speed);
                                    } else if (cap < single->speed) {
                                        // Keep external limits, but steering cannot slow
                                        // the current stride before its footfall.
                                        speed = std::min(speed_before_caps, single->speed);
                                        p.awaiting_footfall = true;
                                        swing_out = true;
                                    }
                                } else {
                                    p.braking_to_stop = cap < s.speed;
                                    speed = std::min(speed, cap);
                                }
                            }
                        }
                        // LR13-24. A routed reversal can exhaust the braking step after
                        // the moving yaw was budgeted. With no travel, keep the body's
                        // last heading, including its half-step offset from the squad.
                        if (swing_out && !p.walking_turn && speed == zero && single && accelerates_during_start(*single))
                            p.facing = single->facing;
                        else if (!p.finish_leg) p.facing = met ? heading.value()
                            : math::wrap_turn(a.add(s.facing, std::clamp(error, a.sub(zero, budget), budget)));
                        if (stride && p.braking_to_stop && !p.walking_turn) {
                            p.facing = s.facing;
                            hold_bearing = true;
                        }
                        // On a direct departure a small sideways offset from
                        // the first few strides does not retarget the entire
                        // straight. Keep the order bearing within one step of
                        // the line, without exceeding this tick's yaw budget.
                        if (!hold_bearing && stride && met && !p.braking_to_stop && speed > zero) {
                            const auto leg = a.sub(nodes.back(), nodes.front());
                            const auto course = math::atan2_turn(leg.y, leg.x);
                            if (course && absolute(math::wrap_turn(a.sub(course.value(), s.facing))) <= budget
                                && absolute(dot(a, delta, side(forward(course.value())))) <= a.mul(speed, context.seconds)) {
                                hold_bearing = true;
                                p.facing = course.value();
                            }
                        }
                        // WLPA-84 maps the rows once the squad's facing has caught up with the path heading, so a slow swing
                        // through a corner is one re-map, not one per eighth of a turn.
                        heading_met = math::sin_cos_turn(math::wrap_turn(a.sub(heading.value(), p.facing))).cosine
                            > Fixed::from_ratio(99, 100).value();
                    }
                }
            }
            if (stride_stop && p.braking_to_stop && planted_stop(a, *single)
                && speed <= a.mul(land_double, a.mul(single->profile.deceleration, context.seconds))) speed = zero;
            // WLPA-93: a corner or cosine cap that zeroes a speed the straggler gate had admitted spends no wait.
            if (speed_before_caps > zero && speed == zero) p.straggler_wait_remaining = s.straggler_wait_remaining;
            // LR3-11: the contact layer reads the speed after the corner and braking caps (retail applies them before the
            // collision modifier): a ramp from the last collision-modified speed by the body's acceleration.
            p.assigned_speed = speed;
            if (const auto body = body_of_squad_[i]; body != no_body && bodies_[body].acceleration > zero)
                p.assigned_speed = std::min(speed, a.add(s.collision_speed, a.mul(bodies_[body].acceleration, context.seconds)));
            auto remaining = a.mul(speed, context.seconds);
            std::uint32_t common_mask = std::numeric_limits<std::uint32_t>::max();
            Fixed radius;
            for (const auto member : squad_members_[i]) {
                common_mask &= state_.members[member].mask;
                radius = std::max(radius, state_.members[member].profile.radius);
            }
            const bool temporary = s.temporary_first != 0;
            const auto& route = temporary ? s.temporary_path : s.path;
            auto& tracker = temporary ? p.temporary_next : p.next_node;
            const auto travel_point = [&](Fixed bearing, Fixed length) {
                const auto delta = a.mul(forward(bearing), length);
                if (!single || !single->walker.pivot_ticks[0] || temporary || length <= zero)
                    return a.add(p.position, delta);
                // Brake on the committed displacement. When the hull is
                // still steering, the new bearing owns travel instead.
                return walker_step(a, p.position, delta, length, single->walker,
                    p.braking_to_stop && bearing == s.facing && !p.redirect_stop && s.speed > zero);
            };
            if (swing_out && remaining > zero) {
                // A moving body turns throughout its braking step. Sample halfway
                // along the short arc for travel, retaining the full yaw for display.
                const auto arc = math::wrap_turn(a.sub(p.facing, s.facing));
                const auto bearing = !p.walking_turn && stride_stop && s.speed > zero && single->state == LandWalkState::moving
                    ? math::wrap_turn(a.add(s.facing, a.div(arc, land_double))) : p.facing;
                const auto next = travel_point(bearing, remaining);
                // Keep the existing route if the arc would cut off the
                // destination. The tracker below can still take the legal leg.
                const auto clear_return = [&](Vec2 goal) {
                    if (!land_segment_admitted(context.grid, next, goal, radius, common_mask, s.occupation_width)) return false;
                    // A forward start can curve clear of a parked body. A
                    // reversal initially moves away from its goal, so reserve
                    // swing room beside the leg before leaving the path. Use
                    // the original bearing throughout that reversal.
                    const auto origin = route.nodes.front();
                    const auto leg = a.sub(goal, origin);
                    if (dot(a, leg, forward(s.turn_start_heading)) >= zero) return true;
                    const auto length_squared = dot(a, leg, leg);
                    const auto width = a.add(radius, radius);
                    for (const auto& other : bodies_) {
                        if (other.squad == i || other.moving || other.radius <= zero || airborne(other)) continue;
                        const auto reach = a.add(width, other.radius);
                        if (other.position.x < a.sub(std::min(origin.x, goal.x), reach)
                            || other.position.x > a.add(std::max(origin.x, goal.x), reach)
                            || other.position.y < a.sub(std::min(origin.y, goal.y), reach)
                            || other.position.y > a.add(std::max(origin.y, goal.y), reach)) continue;
                        const auto offset = a.sub(other.position, origin);
                        const auto t = length_squared > zero
                            ? std::clamp(a.div(dot(a, offset, leg), length_squared), zero, one) : zero;
                        if (a.length(a.sub(offset, a.mul(leg, t))) < reach) return false;
                    }
                    return true;
                };
                const bool rejoin = p.walking_turn && !p.routed_start && !p.awaiting_footfall
                    && !p.braking_to_stop && tracker < route.nodes.size() && !clear_return(route.nodes[tracker]);
                if (!rejoin) {
                    if (a.valid && land_segment_admitted(context.grid, p.position, next, radius, common_mask, s.occupation_width)) p.position = next;
                    else { p.terrain_blocked = true; p.terrain_target = next; }
                    remaining = zero;
                }
            }
            while (!p.awaiting_footfall && tracker < route.nodes.size()) {
                const auto delta = a.sub(route.nodes[tracker], p.position);
                const auto distance = a.length(delta);
                if (!a.valid) break;
                if (distance == zero) { ++tracker; continue; }
                if (remaining <= zero) break;
                const auto heading = math::atan2_turn(delta.y, delta.x);
                if (!heading) { a.valid = false; break; }
                if (!steered) p.facing = heading.value();
                const auto travel = std::min(distance, remaining);
                auto next = travel == distance ? route.nodes[tracker]
                    : a.add(p.position, a.mul(delta, a.div(travel, distance)));
                if (hold_bearing && (travel < distance || p.braking_to_stop)) {
                    const auto straight = travel_point(p.facing, travel);
                    if (land_segment_admitted(context.grid, p.position, straight, radius, common_mask, s.occupation_width)) next = straight;
                }
                if (!a.valid || !land_segment_admitted(context.grid, p.position, next, radius, common_mask, s.occupation_width)) {
                    p.terrain_blocked = true; p.terrain_target = next; break;
                }
                p.position = next;
                remaining = a.sub(remaining, travel);
                if (travel == distance) ++tracker;
            }
            if (!p.redirect_stop && !swing_out && stride_stop && p.braking_to_stop && single->walker.variant && speed_before_caps > zero
                && speed == zero && tracker + 1 == route.nodes.size()) tracker = route.nodes.size();
            if (stride_stop && p.braking_to_stop && tracker == route.nodes.size() && remaining > zero) {
                const auto next = travel_point(p.facing, remaining);
                if (a.valid && land_segment_admitted(context.grid, p.position, next, radius, common_mask, s.occupation_width)) p.position = next;
                else { p.terrain_blocked = true; p.terrain_target = next; }
            }
            p.valid = a.valid;
            if (p.position != s.position) {
                p.speed = speed;
                // Progress is a real displacement: a rounding-sized step of a degenerate route is none (WLPA-96, #6115).
                Arithmetic moved;
                if (moved.length(moved.sub(p.position, s.position)) >= Fixed::from_raw(Fixed::scale / 256) || !moved.valid) ++p.progress;
            } else if (steered && p.facing != s.facing) {
                ++p.progress; // rotating at zero speed (the cosine cap) is progress, so it is no deadlock (LR3-11)
            }
            // WLPA-84 (as in retail): when the path heading leaves the last mapped axis by more than dot 0.99,
            // or the slots were never mapped, the members are re-assigned to rows behind the container once the facing has
            // caught up with the heading (the remake's facing lags it). The new slots
            // go to staged_slot_ (this squad's members only); nothing shared is written from the partition.
            // The placement query used the resting layout. Expanding it into new marching
            // rows during an idle push can immediately cover the peer again (#6115).
            if (!separating_teams && p.position != s.position && s.has_formation && squad_members_[i].size() > 1) {
                bool extents = true;
                for (const auto member : *roster) extents &= state_.members[member].hard_y > zero;
                const auto next_axis = forward(p.facing);
                const bool stale = !s.has_mapped
                    || dot(a, next_axis, forward(s.mapped_axis)) <= Fixed::from_ratio(99, 100).value();
                if (extents && stale && heading_met && a.valid) {
                    const auto slots = mapped_rows(s, next_axis, state_.members, *roster,
                        context.spacing ? context.spacing->factor(s.object) : one);
                    if (!slots) a.valid = false;
                    else {
                        Fixed rear;
                        for (const auto member : squad_members_[i]) staged_slot_[member] = state_.members[member].slot;
                        for (std::size_t k = 0; k < roster->size(); ++k) {
                            staged_slot_[(*roster)[k]] = (*slots)[k];
                            rear = std::max(rear, a.sub(zero, (*slots)[k].x));
                        }
                        p.remapped = true; p.has_mapped = true; p.mapped_axis = p.facing; p.rear_extent = rear;
                    }
                }
                p.valid = a.valid;
            }
        }
    });
    if (!run) return run;
    for (const auto& p : squad_proposals_) if (!p.valid) return overflow();
    // Generic-team members propose first (their motion is their own); the body pair sweep then reverts a blocked
    // container or generic member; formation soldiers follow the container's final position (second pass).
    const auto member_pass = [this, &context](std::size_t partition) {
        const auto range = partition_range(partition, state_.members.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& m = state_.members[i];
            const auto& s = state_.squads[m.squad];
            if (s.generic_team != context.generic_pass) continue;
            const auto maximum = m.deployed_walk_speed > zero ? std::min(m.speed_limit(), m.deployed_walk_speed) : m.speed_limit();
            const auto& parent = squad_proposals_[m.squad];
            auto& p = proposals_[i];
            p = {true, false, m.position, m.facing, m.speed, m.stop_velocity, m.state};
            p.transition_frame = m.transition_frame;
            p.stride_cursor = m.walker.cursor; p.stop_variant = m.walker.variant;
            p.move_step = m.walker.move_step;
            p.secondary_facing = m.secondary_facing;
            // WLPA-36/69: only a generic-team member has a terrain record of its own.
            if (s.generic_team) { p.terrain_blocked = parent.terrain_blocked; p.terrain_target = parent.terrain_target; }
            member_visits_[i] = 0;
            p.next_node = m.next_node; p.temporary_next = m.temporary_next;
            if (parent.airborne) {
                p.motion_input.flight_path_started = state_.tick == s.following_start;
                p.position = parent.position;
                p.facing = parent.facing;
                p.speed = parent.speed;
                p.state = LandWalkState::moving;
                continue;
            }
            if (!duel_members_.empty() && std::find(duel_members_.begin(), duel_members_.end(), m.object) != duel_members_.end())
                continue;
            // Hold the actual member pose, including facing. The parent may have
            // stopped short of its slot and must not steer the construction socket.
            if (m.gates.animation_prevents_movement && builder_locked(m.squad)) continue;
            if (context.left(m.object)) {
                p.speed = zero; p.stop_velocity = zero; p.state = LandWalkState::stopped;
                p.transition_frame = zero; p.stride_cursor = p.move_step = {}; p.stop_variant = 0;
                continue;
            }
            Arithmetic a;
            const auto axis = forward(parent.facing);
            Vec2 target;
            const bool stationary_turn = s.order == LandMoveOrder::idle && s.turning;
            const bool coasting = stationary_turn && !s.has_formation && point_stride(m);
            if (stationary_turn) {
                target = coasting ? parent.position : m.position;
            } else if (s.generic_team) {
                const auto& route = s.temporary_first ? s.temporary_path : s.path;
                auto& tracker = s.temporary_first ? p.temporary_next : p.next_node;
                while (tracker < route.nodes.size() && route.nodes[tracker] == m.position) ++tracker;
                target = tracker < route.nodes.size() ? route.nodes[tracker] : m.position;
            } else if (!s.has_formation && s.next_node == 1 && !s.path.nodes.empty()
                && s.position == s.path.nodes.front() && parent.position == s.position && parent.facing != s.facing) {
                // At the start of a replacement path the tracking offset belongs to
                // the old order. Hold position through the pivot. At later corners
                // the member still needs to close the gap to its current waypoint.
                target = m.position;
            } else {
                const auto slot = parent.remapped ? staged_slot_[i] : m.slot;
                target = a.add(parent.position, a.add(a.mul(axis, slot.x), a.mul(side(axis), slot.y)));
                // A lone walker has no formation slot to recover after arrival.
                // A sub-progress residual must not open another start clip.
                if (!s.has_formation && s.order == LandMoveOrder::reached && m.walker.pivot_rate > zero
                    && m.state == LandWalkState::stopped && m.speed == zero
                    && a.length(a.sub(target, m.position)) < Fixed::from_raw(Fixed::scale / 256))
                    target = m.position;
            }
            const auto error = a.sub(target, m.position);
            const auto distance = a.length(error);
            // WLPA-58: an idle squad that a push sends aside has no order of its own. While its container stands, its soldiers
            // finish their slots as after an arrival; walking on the old heading they would circle them, and the container waits
            // for them. A squad that runs from a crusher walks a contact route too and keeps its own movement (LC-110).
            bool pushed_aside = false;
            if (s.order == LandMoveOrder::recovering && s.temporary_first != 0 && parent.speed == zero) {
                const auto row = std::lower_bound(state_.contacts.begin(), state_.contacts.end(),
                    std::pair{s.temporary_first, s.temporary_second},
                    [](const auto& entry, const auto& key) { return std::pair{entry.first, entry.second} < key; });
                pushed_aside = row != state_.contacts.end() && row->first == s.temporary_first
                    && row->second == s.temporary_second && row->state == LandContactState::infantry_push;
            }
            const bool passive_slot = (s.order == LandMoveOrder::reached || pushed_aside) && s.has_formation && !s.generic_team;
            auto direction = axis;
            // LR3-15 lateral correction, capped at 0.5. At parent stop, finish passive slot recovery.
            // WLPA-96: do not normalize sub-progress rounding at the end of a
            // braking step into a fresh bearing for the planted body.
            const bool planted = m.walker.variant && !s.generic_team && !s.has_formation
                && parent.speed == zero && parent.next_node == s.path.nodes.size()
                && distance < Fixed::from_raw(Fixed::scale / 256);
            if (planted) direction = axis;
            else if ((s.generic_team || parent.speed == zero) && distance > zero) direction = a.mul(error, a.div(one, distance));
            else {
                const auto lateral = dot(a, error, side(axis));
                const auto blend = std::clamp(a.div(lateral, ten), Fixed::from_raw(-Fixed::scale / 2), Fixed::from_raw(Fixed::scale / 2));
                direction = a.add(axis, a.mul(side(axis), blend));
            }
            // WLPA-58/59: member-local avoidance remains available while the parent waits for lagging slots, but only
            // while the body holds a qualifying contact (the peers were gathered from the container's rows).
            const std::vector<std::size_t>* peers = nullptr;
            {
                const auto body = s.generic_team ? body_of_member_[i] : body_of_squad_[m.squad];
                if (!passive_slot && straggler_repulsion_ && body != no_body && distance > zero) peers = &body_peers_[body];
            }
            static const std::vector<std::size_t> no_peers;
            const auto& repulsion_peers = peers ? *peers : no_peers;
            if (!repulsion_peers.empty()) {
                const auto length = a.length(direction);
                if (length > zero) direction = a.mul(direction, a.div(one, length));
                const auto requested = parent.speed == zero ? std::min(maximum, a.div(distance, context.seconds))
                    : land_member_desired_speed(parent.speed, maximum, dot(a, error, axis), false);
                const auto speed = approach(a, m.speed, requested, m.profile, context.seconds);
                const auto avoidance = [&](std::size_t peer) -> Vec2 {
                    if (maximum <= zero) return {};
                    const auto& other = state_.members[peer];
                    if (other.squad == m.squad) return {};
                    const auto reach = a.mul(a.add(m.profile.radius, other.profile.radius), Fixed::from_ratio(13, 10).value());
                    const auto offset = a.sub(other.position, m.position);
                    if (reach <= zero || a.length(offset) >= reach) return {};
                    const auto lateral = a.mul(side(direction), reach);
                    const auto valid_side = [&](bool positive) {
                        const auto endpoint = positive ? a.add(other.position, lateral) : a.sub(other.position, lateral);
                        const auto forward_reach = a.mul(direction, reach);
                        return land_segment_admitted(context.grid, other.position, endpoint, m.profile.radius, m.mask, m.profile.occupation_width)
                            && land_segment_admitted(context.grid, a.sub(endpoint, forward_reach), a.add(endpoint, forward_reach), m.profile.radius, m.mask,
                                m.profile.occupation_width);
                    };
                    const bool positive = dot(a, offset, side(direction)) < zero;
                    auto chosen = positive ? lateral : a.mul(lateral, Fixed::from_raw(-Fixed::scale));
                    if (!valid_side(positive)) {
                        if (!valid_side(!positive)) return {};
                        chosen = a.mul(chosen, Fixed::from_raw(-Fixed::scale));
                    }
                    return a.mul(chosen, std::clamp(a.div(speed, maximum), zero, one));
                };
                Vec2 best{};
                Fixed best_length;
                std::size_t best_index = repulsion_peers.size();
                for (std::size_t c = 0; c < repulsion_peers.size(); ++c) {
                    const auto candidate = avoidance(repulsion_peers[c]);
                    const auto candidate_length = a.length(candidate);
                    if (candidate_length > best_length) { best = candidate; best_length = candidate_length; best_index = c; }
                }
                auto correction = best;
                for (std::size_t c = 0; c < repulsion_peers.size(); ++c) if (c != best_index) {
                    const auto candidate = avoidance(repulsion_peers[c]);
                    if (dot(a, candidate, best) >= Fixed::from_raw(-Fixed::scale / 2)) correction = a.add(correction, candidate);
                }
                direction = a.add(direction, correction);
            }
            // A soldier that stands in its place keeps the heading it has: only a squad that walks or turns gives it another
            // one, and only a soldier away from its place turns towards that place. A sub-progress residual is no distance.
            const bool in_place = s.has_formation && !s.generic_team && !s.turning && !parent.turning && parent.speed == zero
                && distance < Fixed::from_raw(Fixed::scale / 256);
            auto heading = s.generic_team || in_place ? m.facing : parent.facing;
            const bool single_pivot = stationary_turn || (!s.has_formation && !s.generic_team && (s.turning || parent.pivot.clip));
            const bool follow_hull = parent.walking_turn || parent.routed_start || parent.awaiting_footfall;
            if (!in_place && !single_pivot && !follow_hull && (distance > zero || parent.speed > zero)) {
                const auto angle = math::atan2_turn(direction.y, direction.x);
                if (angle) heading = angle.value(); else a.valid = false;
            }
            // A lone vehicle has one pose. The anchor its dropped walk left behind does not turn the standing body.
            if (s.order == LandMoveOrder::dropped && !s.generic_team && !s.has_formation && m.speed == zero
                && m.walker.pivot_rate == zero) heading = m.facing;
            const bool aimed = !context.aim_headings.empty() && context.aim_headings[i].has_value();
            if (aimed) heading = *context.aim_headings[i];
            const auto yaw = math::wrap_turn(a.sub(heading, m.facing));
            const auto rate = s.turning && m.walker.pivot_rate > zero ? m.walker.pivot_rate : m.profile.turn_rate;
            const auto turn = a.mul(rate, context.seconds);
            // WLPA-79: members mirror the squad turning state; the avoidance-swung heading steers
            // facing through the rate clamp but never zeroes speed.
            // WLPA-58/85: after arrival a soldier turns toward its own slot at zero walk speed.
            // Walking on the old heading while turning can put the slot inside a permanent circle.
            // A short push can put the container inside a walker's turn circle.
            // Only a walker without a base path keeps recovering after release.
            // On an ordered move, restrict the turn to the actual infantry detour.
            const auto walker_detour = [&] {
                if (!s.temporary_first) return s.path.nodes.empty() && s.order == LandMoveOrder::reached;
                if (s.path.nodes.empty()) return true;
                const auto peer = body_index(s.temporary_first == s.object ? s.temporary_second : s.temporary_first);
                return peer < bodies_.size() && bodies_[peer].group == units::LandCollisionGroup::infantry;
            };
            const bool walker_recovery = !s.generic_team && !s.has_formation && !planted && !single_pivot
                && !follow_hull && !parent.braking_to_stop && walker_detour()
                && m.walker_needs_start_turn(yaw, turn);
            const bool recovery_turn = (passive_slot || walker_recovery) && distance > zero && turn > zero
                && absolute(yaw) > Fixed::from_raw(turn.raw() / 2);
            const bool planting = stationary_turn && (m.speed > zero || m.walker.variant);
            const bool turning = (!s.generic_team && parent.turning && !planting) || recovery_turn;
            const auto primary_turn = !s.generic_team && s.turning ? pivot_budget(turn, m.profile.turn_rate) : turn;
            p.facing = math::wrap_turn(a.add(m.facing, std::clamp(yaw, a.sub(zero, primary_turn), primary_turn)));
            p.motion_input.heading_error = stationary_turn ? math::wrap_turn(a.sub(s.turn_start_heading, m.facing)) : yaw;
            p.motion_input.valid = true;
            bool allowed = stationary_turn || (follows(s) && state_.tick >= s.following_start);
            if (s.generic_team) {
                if (allowed && distance > zero && p.state == LandWalkState::stopped && m.profile.walk_transition)
                    p.state = LandWalkState::starting;
                allowed &= parent.start_admitted;
            }
            if (p.state == LandWalkState::deploying || p.state == LandWalkState::undeploying) {
                if (m.gates.turret_aligned && m.gates.deployment_almost_finished)
                    p.state = p.state == LandWalkState::deploying ? LandWalkState::deployed : LandWalkState::stopped;
                allowed = false;
            }
            if ((p.state == LandWalkState::deployed && m.deployed_walk_speed == zero) || m.gates.animation_prevents_movement) allowed = false;
            // LR13-17: a stationary pivot owns its own clock. Start from rest only
            // after the body has reached the departure bearing.
            if (allowed && m.walker.pivot_rate > zero && (p.state == LandWalkState::stopped
                || p.state == LandWalkState::turning || p.state == LandWalkState::starting)) {
                if (turning) p.state = LandWalkState::turning;
                else if (p.state == LandWalkState::turning && m.speed == zero) p.state = LandWalkState::stopped;
            }
            if (allowed && parent.start_admitted && (distance > zero || s.next_node < s.path.nodes.size())
                && p.state == LandWalkState::stopped)
                p.state = m.profile.walk_transition ? LandWalkState::starting : LandWalkState::moving;
            if (p.state == LandWalkState::starting) {
                if (m.state == LandWalkState::stopped && context.point_clip(m.squad) > zero)
                    p.stop_velocity = zero;
                if (start_gate_open(m)) p.state = LandWalkState::moving;
                else {
                    allowed = allowed && !turning && accelerates_during_start(m);
                    // LR13-17: the clip clock is independent of the distance covered.
                    p.transition_frame = a.add(m.transition_frame, one);
                }
            }
            if (p.state != LandWalkState::starting) p.transition_frame = zero;
            if (p.state == LandWalkState::turning && !m.gates.turn_almost_finished) allowed = false;
            Fixed desired;
            if (allowed && distance > zero) {
                desired = (s.generic_team || parent.speed == zero) ? std::min(maximum, a.div(distance, context.seconds))
                    : land_member_desired_speed(parent.speed, maximum, dot(a, error, axis), turning);
                if (follow_hull || coasting || parent.point_end) desired = std::min(maximum, parent.speed);
                if (turning) desired = zero;
                // WLPA-90: a lone vehicle beside its standing anchor drives no faster than its turn toward it allows. At full
                // speed an anchor inside the turning circle is never reached and the body circles it for ever. An anchor within
                // one full step needs no turn: the step ends on it.
                else if (!s.generic_team && !s.has_formation && s.speed == zero && parent.speed == zero
                    && m.walker.pivot_rate == zero && distance > a.mul(maximum, context.seconds))
                    desired = std::min(desired, a.mul(maximum, land_corner_fraction(forward(p.facing), error, turn_limits(m.squad))));
            }
            if (s.generic_team) {
                // WLPA-38: a generic-team member is its own body and reads its own rows. A formation soldier reads none:
                // the container's rows already shaped the parent speed it follows.
                const auto body = body_of_member_[i];
                const auto id = m.object;
                if (body != no_body) for (auto k = adjacency_offset_[body]; k < adjacency_offset_[body + 1]; ++k) {
                    ++member_visits_[i];
                    const auto& contact = state_.contacts[adjacency_row_[k]];
                    if (contact.state == LandContactState::resolved) continue;
                    if ((id == contact.first && contact.first_stopped) || (id == contact.second && contact.second_stopped)) desired = zero;
                    if (id == contact.first && contact.first_speed_limit) desired = std::min(desired, *contact.first_speed_limit);
                    if (id == contact.second && contact.second_speed_limit) desired = std::min(desired, *contact.second_speed_limit);
                }
            }
            const auto& stride = m.walker;
            bool braking = parent.braking_to_stop;
            if (stride.frames[1] && s.generic_team && desired > zero && !s.temporary_first
                && p.next_node + 1 == s.path.nodes.size() && !s.awaiting_splice) {
                const auto cap = brake_cap(zero, m.profile.deceleration, distance, context.seconds, maximum);
                braking = cap < m.speed;
                desired = std::min(desired, cap);
            }
            if ((!allowed || desired == zero) && (p.state == LandWalkState::moving || p.state == LandWalkState::turning)) {
                p.state = LandWalkState::stopping; p.stop_velocity = m.speed;
            }
            // The point stride already applied its decrement and the pair sweep.
            p.speed = coasting || parent.point_end ? parent.speed : recovery_turn && allowed ? zero
                : approach(a, m.speed, desired, m.profile, context.seconds);
            p.assigned_speed = desired;
            if (m.deployed_walk_speed > zero) p.state = LandWalkState::deployed;
            else if (turning && allowed) p.state = LandWalkState::turning;
            else if (desired > zero && p.state != LandWalkState::starting) p.state = LandWalkState::moving;
            if (p.state == LandWalkState::stopping && p.speed == zero
                && (!m.profile.walk_transition || (m.gates.stop_point && m.gates.stop_almost_finished))) p.state = LandWalkState::stopped;
            // LR13-09/24. The saved MOVE clock and the interpolated pose
            // consume the same fraction of the member's available yaw.
            const bool walking = stride.frames[1] && p.state == LandWalkState::moving && !braking;
            p.motion_input.turn_fraction_valid = s.generic_team || walking;
            if (p.motion_input.turn_fraction_valid && allowed && !turning && distance > zero && p.speed > zero && turn > zero)
                p.motion_input.turn_fraction = a.div(std::min(absolute(yaw), turn), turn);
            // LR13-18. Select once from the last moving stride. Subsequent samples
            // use the retained approach speed, including after the body comes to rest.
            p.move_step = zero;
            if (parent.point_end) {
                p.state = LandWalkState::stopping;
                if (m.state == LandWalkState::starting) {
                    // LR13-18. Keep the interrupted start clock until the forced path check.
                    p.transition_frame = m.transition_frame;
                    p.stop_velocity = m.speed;
                    p.stop_variant = 1;
                    p.stride_cursor = stride.steps[1];
                }
            } else if (stride.frames[1] && maximum > zero) {
                const auto cycle = Fixed::from_integer(stride.frames[0]).value();
                const bool ending = p.state == LandWalkState::stopping
                    || (braking && (p.state == LandWalkState::moving || stride.variant));
                if (ending && (stride.variant || m.speed > zero)) {
                    p.state = LandWalkState::stopping;
                    if (!stride.variant) {
                        const auto region = stop_region(m);
                        p.stop_variant = region.variant;
                        p.stride_cursor = region.offset;
                        if (parent.braking_to_stop && (follow_hull || stride.pivot_ticks[0]))
                            p.stride_cursor = a.add(p.stride_cursor, stride.steps[p.stop_variant]);
                        p.stop_velocity = m.speed;
                    } else if (parent.braking_to_stop && parent.speed == zero && planted_stop(a, m)) {
                        p.speed = zero;
                        if (!follow_hull || parent.redirect_stop)
                            p.stride_cursor = Fixed::from_integer(stride.frames[stride.variant]).value();
                    } else {
                        // LR13-18: the end clip runs at the movement multiplier even on a slow approach.
                        p.stride_cursor = a.add(stride.cursor, stride.steps[stride.variant]);
                    }
                    const auto end = Fixed::from_integer(stride.frames[p.stop_variant]).value();
                    p.stride_cursor = std::min(p.stride_cursor, end);
                    if (p.stride_cursor == end && p.speed == zero) {
                        p.state = LandWalkState::stopped;
                        p.stop_variant = 0; p.stride_cursor = zero;
                    }
                } else {
                    p.stop_variant = 0;
                    if (p.state == LandWalkState::starting || p.state == LandWalkState::moving) {
                        const auto fraction = p.state == LandWalkState::starting ? one
                            : std::max(a.div(p.speed, maximum), p.motion_input.turn_fraction);
                        const auto prior = stride.variant ? zero : stride.cursor;
                        const auto advance = a.mul(stride.steps[0], fraction);
                        if (p.state == LandWalkState::moving) p.move_step = advance;
                        p.stride_cursor = Fixed::from_raw(a.add(prior, advance).raw() % cycle.raw());
                        if (stride.pivot_rate > zero && m.state == LandWalkState::starting && p.state == LandWalkState::moving) {
                            // The departure clock already advanced through the last
                            // start pose. Carry its first whole frame beyond the
                            // boundary, capped at one full-speed step.
                            const auto crossed = Fixed::from_integer(1 + prior.raw() / Fixed::scale).value();
                            const auto phase = std::min(stride.steps[0], crossed);
                            p.stride_cursor = stride.pivot_ticks[0] ? Fixed::from_raw(phase.raw() % cycle.raw()) : zero;
                        }
                        if (parent.redirect_stop && !stride.variant && p.speed > zero)
                            p.state = LandWalkState::stopping;
                    } else {
                        p.stride_cursor = zero;
                        if (ending && p.speed == zero) p.state = LandWalkState::stopped;
                    }
                }
            }
            // Start/turn/deploy admission is separate from retained deceleration.
            if (allowed && !turning && distance > zero) {
                const auto travel = std::min(distance, a.mul(p.speed, context.seconds));
                // The single member shares its container's rounded endpoint,
                // including a step rounded slightly above the nominal travel. #12441: the hull
                // has to face that step within one turn sample. On a contact route or at a corner
                // the container leads along the path and the walker keeps its own step.
                const auto faces_step = [&] {
                    const auto hull = forward(p.facing);
                    const auto turn_sine = turn < Fixed::from_raw(Fixed::scale / 4) ? math::sin_cos_turn(turn).sine : one;
                    return dot(a, error, hull) > zero && absolute(dot(a, error, side(hull)))
                        <= std::max(a.mul(distance, turn_sine), Fixed::from_raw(Fixed::scale / 256));
                };
                const bool shared = !s.has_formation && stride.pivot_ticks[0] && m.position == s.position
                    && target == parent.position && p.speed == parent.speed && p.speed > zero && faces_step();
                const auto next = shared || travel == distance ? target : a.add(m.position, a.mul(forward(p.facing), travel));
                // WLPA-81: a formation soldier's displacement is written straight through ground stabilization, with no
                // terrain veto (retail clips corners). A generic-team member and a single object (hero, bike, lone vehicle)
                // keep their own occupancy test (WLPA-36/69); a single's refusal reaches its container at the commit.
                if (!s.generic_team && s.has_formation) { if (a.valid) p.position = next; }
                else if (a.valid && land_segment_admitted(context.grid, m.position, next, m.profile.radius, m.mask, m.profile.occupation_width)) p.position = next;
                else { p.speed = zero; p.state = LandWalkState::stopping; p.terrain_blocked = true; p.terrain_target = next; }
            }
            // WLPA-102: the visible hull turns independently. Keep the primary heading for
            // displacement and path tracking, even while the hull catches up after a reversal.
            const auto& profile = m.profile;
            // WLPA-90 can hold the member in place while it brakes from the previous order.
            // Its retained speed can outlast the entire stationary part of a reversal.
            const bool pivot = aimed || (!s.generic_team && s.turning) || (p.position == m.position && p.facing != m.facing);
            if (profile.secondary_angle > zero && (allowed || aimed)
                && (pivot || (distance > zero && p.speed > zero && maximum > zero && p.state == LandWalkState::moving))) {
                const auto error_turn = math::wrap_turn(a.sub(heading, m.secondary_facing));
                const auto coefficient = pivot ? profile.secondary_in_place
                    : std::clamp(a.mul(a.div(absolute(error_turn), profile.secondary_angle), a.div(p.speed, maximum)),
                        profile.secondary_min, profile.secondary_max);
                auto budget = a.mul(turn, coefficient);
                if (pivot) budget = pivot_budget(budget, profile.turn_rate, coefficient);
                p.secondary_facing = math::wrap_turn(a.add(m.secondary_facing,
                    std::clamp(error_turn, a.sub(zero, budget), budget)));
            }
            if (p.terrain_blocked && p.speed == zero) p.motion_input.turn_fraction = zero;
            p.valid = a.valid;
            p.at_slot = p.position == target;
            if (s.generic_team && p.at_slot) {
                const auto& route = s.temporary_first ? s.temporary_path : s.path;
                auto& tracker = s.temporary_first ? p.temporary_next : p.next_node;
                if (tracker < route.nodes.size()) ++tracker;
                p.at_slot = tracker == route.nodes.size();
            }
        }
    };
    context.generic_pass = true;
    run = land_phase(executor, "land-member-proposals", tick_partition_count, member_pass);
    if (!run) return run;
    // The body positions the pair sweep reads: the container's proposed position, or a generic member's own.
    const auto proposed_position = [this](const Body& body) {
        if (body.pad) return body.position; // LE-OCCUPY: a pad never proposes a move
        return body.container ? squad_proposals_[body.squad].position : proposals_[body.member].position;
    };
    if (!reference_pair_scans_) {
        core::tick_profile::Scope phase("land-movement-index");
        run = land_phase(executor, "land-member-proposals", tick_partition_count, [this, &proposed_position](std::size_t partition) {
            const auto range = partition_range(partition, bodies_.size());
            for (auto b = range.begin; b < range.end; ++b) {
                const auto& body = bodies_[b];
                body_proposed_[b] = proposed_position(body);
                neighbours_.bodies[b] = {body.position, body_proposed_[b], body.radius, !body.terrain_only};
            }
        });
        if (!run) return run;
        core::tick_profile::Scope build("land-movement-index-build");
        neighbours_.build(grid.terrain().spacing());
    } else {
        for (std::size_t b = 0; b < bodies_.size(); ++b) body_proposed_[b] = proposed_position(bodies_[b]);
    }
    const bool indexed = !reference_pair_scans_ && neighbours_.safe();
    context.indexed = indexed;
    // Swept pair checks read immutable proposals and write disjoint flags. The subsequent ordered
    // reduction stops blocked bodies without cross-body writes from worker threads.
    run = land_phase(executor, "land-member-proposals", tick_partition_count, [this, &context](std::size_t partition) {
        const auto range = partition_range(partition, bodies_.size());
        for (auto b = range.begin; b < range.end; ++b) {
            const auto& body = bodies_[b];
            pair_blocked_[b] = 0;
            pair_blocker_[b] = 0;
            pair_visits_[b] = 0;
            if (body.radius <= zero || body.pad) continue;
            Arithmetic a;
            const auto proposed = body_proposed_[b];
            auto& candidates = neighbour_candidates_[b];
            if (context.indexed) neighbours_.query(b, candidates);
            const auto count = context.indexed ? candidates.size() : bodies_.size();
            pair_visits_[b] = static_cast<std::uint32_t>(count);
            for (std::size_t candidate = 0; candidate < count; ++candidate) {
                const auto j = context.indexed ? candidates[candidate] : candidate;
                const auto& other = bodies_[j];
                if (body.squad == other.squad || other.radius <= zero || passes_through(body, other)) continue;
                const auto radius = a.add(body.radius, other.radius);
                const auto delta = a.sub(a.sub(proposed, body.position), a.sub(body_proposed_[j], other.position));
                const auto offset = a.sub(body.position, other.position);
                const auto length_squared = dot(a, delta, delta);
                const auto t = length_squared > zero
                    ? std::clamp(a.div(a.sub(zero, dot(a, offset, delta)), length_squared), zero, one) : zero;
                const auto closest = a.length(a.add(offset, a.mul(delta, t)));
                if (closest < radius && proposed != body.position) {
                    if (body_proposed_[j] == other.position && clear_vehicle_approach(body, other, body.position, proposed)) {
                        auto turned = body;
                        turned.facing = squad_proposals_[body.squad].facing;
                        if (turned.facing == body.facing || clear_vehicle_approach(turned, other, body.position, proposed)) continue;
                    }
                    // WLPA-83: two moving Infantry/Bike containers of different squads with opposed or crossing headings
                    // never veto each other; the contact row (repulse) and the soldier steering (WLPA-59) separate them.
                    // Same-direction pairs keep the hard veto.
                    if (soft_opposed(body, other, straggler_repulsion_)) continue;
                    // Same direction: the container ahead keeps moving; only the one behind is held by the pair.
                    if (leads(body, other, straggler_repulsion_)) continue;
                    // A formation speed cap can bring hard vehicles into the swept guard together. Let the leading
                    // member move away from the other's committed position; the trailing member still takes the veto.
                    // The positive dot product makes separation increase throughout this linear step.
                    if (!context.formation_speeds.empty() && body.container && other.container && body.active && other.active
                        && context.formation_speeds[body.squad] && context.formation_speeds[other.squad]
                        && state_.squads[body.squad].formation != 0
                        && state_.squads[body.squad].formation == state_.squads[other.squad].formation
                        && same_heading(body.facing, other.facing) && ahead_of(body, other)
                        && dot(a, offset, a.sub(proposed, body.position)) > zero) continue;
                    // WLPA-96: a container on the contact route of this very pair (a push or an escape) may step straight away
                    // from the other's committed position. The other keeps its own veto. A pusher that drives on behind it
                    // closes the gap faster than a standing body can leave, and used to hold the body it was pushing.
                    if (body.container && body.active) {
                        const auto& route = state_.squads[body.squad];
                        if (route.temporary_first == std::min(body.object, other.object)
                            && route.temporary_second == std::max(body.object, other.object)
                            && dot(a, offset, a.sub(proposed, body.position)) > zero) continue;
                    }
                    // WLPA-57/82: a moving soft body against an idle soft body is no hard pair either; the moving/stopped
                    // contact decides (repulsion, or truncate / path-around / push when the move ends on the idle body).
                    if (straggler_repulsion_ && body.active && !other.active && !other.pad
                        && state_.squads[other.squad].order != LandMoveOrder::yielded
                        && soft_group(body.group) && soft_group(other.group)) continue;
                    // Existing overlap may separate, but never deepen.
                    if (a.length(offset) < radius
                        && a.length(a.sub(proposed, other.position)) > a.length(offset)) continue;
                    // WLPA-97: a pair whose contact took the terminal no_action rung is not held while both bodies move: no
                    // veto is permanent, and an idle body is never walked through. The rows are the committed ones the
                    // adjacency was built from before the proposals.
                    bool released = false;
                    for (auto k = adjacency_offset_[b]; body.moving && other.moving && k < adjacency_offset_[b + 1] && !released; ++k) {
                        const auto& row = state_.contacts[adjacency_row_[k]];
                        released = row.state == LandContactState::no_action
                            && (row.first == other.object || row.second == other.object);
                    }
                    if (released) continue;
                    // The blocker recorded for the contact service is the lowest object id, whatever the candidate order.
                    pair_blocked_[b] = 1;
                    if (!pair_blocker_[b] || other.object < pair_blocker_[b]) pair_blocker_[b] = other.object;
                }
            }
            if (!a.valid) pair_blocked_[b] = 2;
        }
    });
    if (!run) return run;
    for (const auto flag : pair_blocked_) if (flag == 2) return overflow();
    for (std::size_t b = 0; b < bodies_.size(); ++b) if (pair_blocked_[b]) {
        const auto& body = bodies_[b];
        if (body.container) {
            // The container stops; its soldiers follow the reverted position in the second pass.
            auto& parent = squad_proposals_[body.squad]; const auto& old = state_.squads[body.squad];
            parent.position = old.position; parent.speed = zero; parent.progress = old.progress;
            parent.next_node = old.next_node; parent.temporary_next = old.temporary_next;
            continue;
        }
        auto& p = proposals_[body.member]; const auto& m = state_.members[body.member];
        p.position = m.position; p.speed = zero; p.state = LandWalkState::stopping;
        p.motion_input.turn_fraction = zero; // the member does not move: no turn budget was consumed
        p.next_node = m.next_node; p.temporary_next = m.temporary_next; p.at_slot = false;
    }
    context.generic_pass = false;
    run = land_phase(executor, "land-member-proposals", tick_partition_count, member_pass);
    if (!run) return run;
    for (const auto& p : proposals_) if (!p.valid) return overflow();
    // LR6-18, LR6-21 (#10877): a flyer whose move has ended keeps flying around its place in the squad.
    for (std::size_t i = 0; i < loiter_steps.size(); ++i) {
        const auto& m = state_.members[i];
        const auto& s = state_.squads[m.squad];
        // A Stop leaves the order dropped, an arrival reached; a squad that never had one is idle.
        if (loiter_steps[i] <= zero || s.generic_team
            || (s.order != LandMoveOrder::reached && s.order != LandMoveOrder::dropped)) continue;
        auto& p = proposals_[i];
        p = {true, false, m.position, m.facing, zero, zero, LandWalkState::stopped};
        p.next_node = m.next_node; p.temporary_next = m.temporary_next;
        p.transition_frame = m.transition_frame;
        p.assigned_speed = zero; p.terrain_target = m.terrain_target;
        FlightPose pose{m.position, m.facing, m.terrain_target};
        const auto* attack = !attack_runs.empty() && attack_runs[i] ? &*attack_runs[i] : nullptr;
        if (!attack && m.strafe_leg != LandStrafeLeg::none) pose.terrain_target = {};
        // SND-46: requesting the replacement path starts the cue, before the hull turns.
        p.motion_input.recovering = !attack;
        p.motion_input.recovery_started = !attack && pose.terrain_target == Vec2{};
        p.motion_input.flight_path_started = attack && attack->started;
        if (attack) {
            p.strafe_leg = attack->leg;
            p.strafe_height = attack->destination.z;
            p.strafe_length = attack->length;
        }
        // Flight continues even though the squad path has ended. Preserve
        // airspeed for the next attack tick, including a change of target.
        auto stride = loiter_steps[i];
        if (attack) p.speed = attack->speed;
        else {
            const auto step = recovery_step(m, m.speed, stride, p.motion_input.recovery_started);
            if (!step) return overflow();
            p.speed = step->speed;
            stride = step->distance;
        }
        if (!advance_flight(grid.terrain(), m, s, pose, seconds, stride, flight_expansion, state_.tick, attack, p.speed < m.speed))
            return overflow();
        p.position = pose.position;
        p.facing = pose.facing;
        p.terrain_target = pose.terrain_target;
    }
    // Build a complete snapshot while preserving scenery. Retain cell-vector capacity at high water.
    std::size_t count = 0;
    const auto append = [&]() -> LandOccupation& {
        if (count == occupations_.size()) occupations_.emplace_back();
        auto& o = occupations_[count++];
        o.primary_cells.clear(); o.secondary_cells.clear();
        o.primary_passability = 0; o.secondary_passability = 0;
        return o;
    };
    for (const auto& old : grid.occupations()) {
        const auto own = std::lower_bound(member_order_.begin(), member_order_.end(), old.object,
            [&](auto index, auto id) { return state_.members[index].object < id; });
        if (own != member_order_.end() && state_.members[*own].object == old.object) continue;
        auto& o = append(); o = old;
    }
    for (const auto i : member_order_) {
        auto& o = append(); o.object = state_.members[i].object;
        const auto& p = proposals_[i];
        const auto& terrain = grid.terrain();
        const auto x = land_cell_of(p.position.x, terrain.spacing(), terrain.width());
        const auto y = land_cell_of(p.position.y, terrain.spacing(), terrain.height());
        if (x && y) o.primary_cells.push_back(*y * terrain.width() + *x);
    }
    occupations_.resize(count);
    // L1 internally orders the snapshot by object ID and transactionally commits its double buffer.
    if (!defer_occupancy) {
        run = commit_occupancy(grid, executor);
        if (!run) return run;
    }
    for (const auto i : member_order_) {
        auto& m = state_.members[i]; const auto& p = proposals_[i];
        member_motion_inputs_[i] = p.motion_input;
        const bool stationary_stride = m.position == p.position && m.walker.pivot_rate > zero
            && p.state == LandWalkState::moving && !m.walker.variant && !p.stop_variant;
        if (m.walker.pivot_ticks[0]) {
            Arithmetic a;
            const auto step = a.sub(p.position, m.position);
            m.walker.prior_step = a.valid ? step : Vec2{};
        }
        if (m.position != p.position) ++m.progress;
        m.position = p.position; m.facing = p.facing; m.speed = p.speed;
        m.secondary_facing = p.secondary_facing;
        m.stop_velocity = p.stop_velocity;
        m.state = m.deployed_walk_speed > zero ? LandWalkState::deployed : p.state;
        m.deployed_walk_speed = {};
        if (!stationary_stride) {
            m.walker.cursor = p.stride_cursor;
            m.walker.move_step = p.move_step;
        }
        m.walker.variant = p.stop_variant;
        m.walker.pivot = squad_proposals_[m.squad].pivot;
        if (m.profile.start_clock) m.transition_frame = p.transition_frame;
        m.assigned_speed = p.assigned_speed; m.collision_speed = p.speed; m.terrain_blocked = p.terrain_blocked;
        m.terrain_target = p.terrain_target;
        m.strafe_leg = p.strafe_leg;
        m.strafe_height = p.strafe_height;
        m.strafe_length = p.strafe_length;
        m.next_node = p.next_node; m.temporary_next = p.temporary_next;
        m.straggler_best_lag = staged_straggler_lag_[i];
    }
    const auto left = [&](std::size_t member) { return context.left(state_.members[member].object); };
    for (std::size_t i = 0; i < state_.squads.size(); ++i) {
        auto& s = state_.squads[i]; const auto& p = squad_proposals_[i];
        const auto old_facing = s.facing;
        const bool was_turning = s.turning;
        if (p.aligned_course) s.turn_start_heading = *p.aligned_course;
        if (p.finish_leg && p.position != s.position && p.next_node == 1) {
            // The new course starts where the outgoing sample actually landed.
            Arithmetic a;
            const auto length = a.length(a.sub(s.path.nodes.back(), p.position));
            if (a.valid && length > zero) {
                s.path.nodes.front() = p.position;
                s.path.length = length;
                s.turn_start_heading = p.facing;
            }
        }
        s.position = p.position; s.facing = p.facing; s.speed = p.speed;
        s.next_node = p.next_node; s.progress = p.progress;
        s.temporary_next = p.temporary_next; s.turning = p.turning;
        s.straggler_wait_remaining = p.straggler_wait_remaining;
        if (!s.generic_team) {
            // A lone caster keeps the heading it reached. Otherwise the next
            // idle proposal would turn it back to the old container heading.
            if (!aim_headings.empty() && squad_members_[i].size() == 1) {
                const auto member = squad_members_[i].front();
                if (aim_headings[member]) s.facing = state_.members[member].facing;
            }
            s.terrain_blocked = p.terrain_blocked; s.terrain_target = p.terrain_target;
            s.assigned_speed = p.assigned_speed; s.collision_speed = p.speed;
            // A single object's own refused step is the container's terrain refusal: the container body is the one the
            // terrain contact re-routes. Until the new route is installed the WLPA-30 lag gate holds the container back.
            if (!s.has_formation && !squad_members_[i].empty()) {
                const auto& single = state_.members[squad_members_[i].front()];
                if (single.terrain_blocked && !s.terrain_blocked) { s.terrain_blocked = true; s.terrain_target = single.terrain_target; }
            }
        }
        if (was_turning && !s.turning) {
            // Logging only: the squad reached its first-segment heading and walks.
            LandMoveTrace event;
            event.kind = LandMoveTrace::Kind::turn_exit; event.tick = state_.tick; event.squad = s.object;
            event.has_old_heading = true; event.old_heading = old_facing; event.new_heading = s.facing;
            emit_trace(event);
        }
        if (p.remapped) {
            LandMoveTrace event; // logging only; read before the axis is replaced
            event.kind = LandMoveTrace::Kind::remap; event.tick = state_.tick; event.squad = s.object;
            event.has_old_heading = s.has_mapped; event.old_heading = s.mapped_axis; event.new_heading = p.mapped_axis;
            emit_trace(event);
            // WLPA-84: slots, mapped axis and rear extent become authoritative together at the end of the re-map step;
            // the WLPA-30 gate reads the new rear extent from the next step.
            for (const auto member : squad_members_[i]) state_.members[member].slot = staged_slot_[member];
            s.has_mapped = true; s.mapped_axis = p.mapped_axis; s.rear_extent = p.rear_extent;
        }
        if (s.generic_team) {
            // LC-83 leader seam: ascending object ID, independent of storage/worker order.
            const auto& roster = squad_members_[i];
            const auto walking = std::find_if_not(roster.begin(), roster.end(), left);
            const auto& leader = state_.members[walking == roster.end() ? roster.front() : *walking];
            s.position = leader.position; s.facing = leader.facing; s.speed = leader.speed;
            s.next_node = leader.next_node; s.temporary_next = leader.temporary_next;
            s.progress = leader.progress;
            // Temporary route ownership lasts until every propagated member tracker ends.
            for (const auto member : roster)
                if (!left(member)) s.temporary_next = std::min(s.temporary_next, state_.members[member].temporary_next);
        }
        // A container pushed to an open spot (WLPA-57) walks its temporary route first; its base path is empty.
        if (active(s.order) && s.next_node == s.path.nodes.size() && !s.generic_team && s.temporary_first == 0) {
            if (p.airborne) {
                // The assigned point anchors future passes. The aircraft has
                // already advanced through it at flight speed.
                s.position = s.path.nodes.back();
                s.speed = s.collision_speed = zero;
            }
            if (!p.braking_to_stop || s.speed == zero || s.has_formation || squad_members_[i].size() != 1
                || !state_.members[squad_members_[i].front()].walker.variant)
                s.order = LandMoveOrder::reached; // WLPA-85: complete on arrival, including the last braking step
        } else if (active(s.order) && s.next_node == s.path.nodes.size()
            // A pushed container that is held on a step has not arrived: its contact route is still open (WLPA-96 ends it).
            && (s.generic_team || s.temporary_next >= s.temporary_path.nodes.size())) {
            bool all_stopped = true;
            // LC-83: without a stop signal a walk transition can stay stopping at rest.
            // Only release the ordinary path when every member really finished it. An
            // exhausted tracker targets the member's current position, even off the end.
            bool finished_base = s.generic_team && s.formation == 0 && !s.temporary_first && !s.path.nodes.empty();
            for (const auto member : squad_members_[i]) {
                if (left(member)) continue;
                const auto& m = state_.members[member];
                const bool at_rest = proposals_[member].at_slot && m.speed == zero;
                const bool stopped = m.state == LandWalkState::stopped || m.state == LandWalkState::deployed;
                all_stopped &= at_rest && stopped;
                finished_base = finished_base && at_rest && m.next_node == s.path.nodes.size()
                    && m.position == s.path.nodes.back()
                    && (stopped || (m.profile.walk_transition && m.state == LandWalkState::stopping
                        && !m.gates.stop_point && !m.gates.stop_almost_finished));
            }
            if (all_stopped || finished_base) {
                s.order = LandMoveOrder::reached;
                if (s.generic_team) {
                    // LC-83: release the wrapper path once all propagated trackers end.
                    s.path = {}; s.next_node = 0;
                    for (const auto member : squad_members_[i]) state_.members[member].next_node = 0;
                }
            }
        }
    }
    work_ = {};
    work_.contact_rows = state_.contacts.size();
    work_.bodies = body_count();
    for (const auto v : member_visits_) work_.contact_visits += v;
    for (const auto v : squad_visits_) work_.contact_visits += v;
    for (const auto v : pair_visits_) work_.pair_candidates += v;
    ++state_.tick;
    return core::Result<void>::success();
}

core::Result<void> LandMovement::commit_occupancy(LandOccupancy& grid, const PartitionExecutor& executor) {
    return grid.commit(occupations_, executor);
}
} // namespace eawr::sim::tactical
