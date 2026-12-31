#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/fighters.hpp"

#include "eawr/sim/math/math.hpp"
#include "../math/wide.hpp"
#include "motion_internal.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>

namespace eawr::sim::tactical {

math::Vec3 clamp_move_destination(const math::Vec3& point, const MapBox& box) noexcept {
    if (!box.move_bounds) return point;
    const auto& bounds = *box.move_bounds;
    const auto bound = [](const math::Fixed value, const math::Fixed low, const math::Fixed high) {
        return value < low ? low : (high < value ? high : value);
    };
    constexpr auto height = math::Fixed::from_raw(std::int64_t{5000} << math::Fixed::fractional_bits);
    return {bound(point.x, bounds.min_x, bounds.max_x), bound(point.y, bounds.min_y, bounds.max_y),
        bound(point.z, math::Fixed::from_raw(-height.raw()), height)};
}

bool on_map(const math::Fixed x, const math::Fixed y, const std::optional<MoveBounds>& bounds) noexcept {
    if (!bounds) return true;
    return !(x < bounds->min_x) && x < bounds->max_x && !(y < bounds->min_y) && y < bounds->max_y;
}

namespace motion_detail {

using math::Fixed;

core::Diagnostic Calc::error(const std::string_view what) const {
    return detail::diagnostic(diagnostic_codes::worker_failure,
        std::string(what) + ": " + (error_ ? error_->message : std::string("arithmetic failure")));
}

void Calc::record(const core::Diagnostic& failure, const std::string_view operation) {
    error_ = failure;
    if (site_ != nullptr) error_->message = std::string(site_) + ": " + error_->message;
    if (!operation.empty()) error_->message += " (" + std::string(operation) + ")";
}

namespace {

// The raw Q24 operands of a failed operation, for its diagnostic (#615).
[[nodiscard]] std::string operands(const Fixed left, const std::string_view operation, const Fixed right) {
    return "raw " + std::to_string(left.raw()) + " " + std::string(operation) + " raw " + std::to_string(right.raw());
}

} // namespace

Fixed Calc::failed_add(const Fixed left, const Fixed right) {
    auto result = math::add(left, right);
    if (!result && !error_) record(result.error(), operands(left, "+", right));
    return result ? result.value() : Fixed{};
}
Fixed Calc::failed_sub(const Fixed left, const Fixed right) {
    auto result = math::subtract(left, right);
    if (!result && !error_) record(result.error(), operands(left, "-", right));
    return result ? result.value() : Fixed{};
}
Fixed Calc::failed_mul(const Fixed left, const Fixed right) {
    auto result = math::multiply(left, right);
    if (!result && !error_) record(result.error(), operands(left, "*", right));
    return result ? result.value() : Fixed{};
}
Fixed Calc::failed_div(const Fixed left, const Fixed right) {
    auto result = math::divide(left, right);
    if (!result && !error_) record(result.error(), operands(left, "/", right));
    return result ? result.value() : Fixed{};
}
Fixed Calc::failed_sqrt(const Fixed value) { return take(math::sqrt(value)); }
Fixed Calc::failed_neg(const Fixed value) { return take(math::negate(value)); }
Fixed Calc::failed_length(const Fixed x, const Fixed y) { return take(math::length(math::Vec2{x, y})); }
Fixed Calc::failed_dot(const Fixed ax, const Fixed ay, const Fixed bx, const Fixed by) {
    return take(math::dot(math::Vec2{ax, ay}, math::Vec2{bx, by}));
}

Fixed clamp180(const Fixed degrees) noexcept {
    constexpr std::int64_t full = 360 * Fixed::scale;
    constexpr std::int64_t half = 180 * Fixed::scale;
    std::int64_t raw = degrees.raw() % full;
    if (raw >= half) {
        raw -= full;
    } else if (raw < -half) {
        raw += full;
    }
    return Fixed::from_raw(raw);
}

// cos_deg and sin_deg of the same turn, from one CORDIC run (#520).
Heading heading(Calc& calc, const Fixed yaw) {
    const auto both = math::sin_cos_turn(calc.div(yaw, whole(360)));
    return {both.cosine, both.sine};
}

bool within_coordinates(const math::Vec3& value) noexcept {
    const auto inside = [](const Fixed component) {
        return component.raw() >= -coordinate_limit_raw && component.raw() <= coordinate_limit_raw;
    };
    return inside(value.x) && inside(value.y) && inside(value.z);
}

Fixed forward_step(Calc& calc, const Fixed expansion, const Fixed length, const Fixed max_speed) {
    Fixed step = expansion;
    if (length < calc.mul(whole(2), step)) {
        step = std::max(min_expansion_distance, calc.div(length, whole(2)));
    }
    return std::max(step, max_speed);
}

std::optional<std::vector<PathNode>> trivial_path(Calc& calc, const Fixed max_speed, const Fixed step,
    const Fixed start_frame, const math::Vec3 position, const Fixed yaw, const Fixed speed, const math::Vec3 target) {
    const Fixed dx = calc.sub(target.x, position.x);
    const Fixed dy = calc.sub(target.y, position.y);
    const Fixed cell_limit = calc.mul(whole(2), step);
    if (!(dx.raw() >= 0 && dy.raw() >= 0 && calc.mul(whole(3), dx) < cell_limit && calc.mul(whole(3), dy) < cell_limit)) {
        return std::nullopt;
    }
    std::vector<PathNode> nodes;
    nodes.push_back({start_frame, position, clamp180(yaw), speed});
    nodes.push_back({calc.add(start_frame, calc.div(calc.length(dx, dy), max_speed)), {target.x, target.y, position.z},
        calc.atan2_deg(dy, dx), Fixed{}});
    return nodes;
}

} // namespace motion_detail

namespace {

using math::Fixed;
using math::Vec2;
using math::Vec3;
using motion_detail::Calc;
using motion_detail::aligned_degrees;
using motion_detail::clamp180;
using motion_detail::coordinate_limit_raw;
using motion_detail::heading;
using motion_detail::min_expansion_distance;
using motion_detail::two_pi;
using motion_detail::whole;
using motion_detail::within_coordinates;

// The speed below which a sampled path keeps its yaw (MV-31), rounded once to Q24.
constexpr Fixed still_speed = Fixed::from_raw(1678); // 0.0001
// How far outside the turn circle a remake-only straight leg ends (MV-17): 1/16 unit.
constexpr Fixed circle_margin = Fixed::from_raw(Fixed::scale / 16);
// The least share of the roll rate a banking frame uses (BK-02): 0.1 rounded once to Q24.
constexpr Fixed min_roll_share = Fixed::from_raw(1677722);
// Arc steps a plan may take before it flies straight to the target.
constexpr int max_arc_steps = 64;
constexpr std::int64_t rate_limit_raw = max_motion_rate * Fixed::scale;
// Numeric limits, not movement rules (MV-01). The slowest authored super capital turns
// at 0.01 * 1.2 > 1/128 degrees/frame. Including Q24 rounding, their speeds are in
// [0.35,1), a,d > 0.02, and vmax/rate < 31. At any accepted endpoints and starting speed
// in [0,vmax], R < 2048, acceleration travel < 25, and 64 arcs/inside-circle exits travel < 64 * 4R.
// Endpoint separation is < 2^20, so each leg (including the final straight) is < 2^21
// units and < 2^23 frames. A straight tangent is < leg + 2*vmax^2/min(a,d) < 2^22 units;
// arc tangents are <= 180*vmax/rate < 5580. Raw spans are < 2^47, deltas/tangents < 2^46.
// Thus the sum of Hermite position terms is < 5 * 2^(3*47+46) < 2^190; velocity
// terms are < 12 * 2^(2*47+46+24) < 2^168. Both fit the existing exact 192 bits.
// A slower ship, or one slowed to its group's time (FM-09), holds its speed for longer:
// split_long_legs keeps every such leg within max_leg_frames = 2^24, a raw span of 2^48. A leg
// < 2^21 units then has position terms < 5 * 2^(3*48+45) < 2^192.
// Helpers subdivide legs. Face turns are <= 180/rate * slowdown and need no Hermite.
// At 1/128 the longest move takes < 2^27 frames, so a group-matched speed for a 40-unit move
// (AV-16's shortest) keeps a few raw units and the search's halved retries stay above zero.
constexpr std::int64_t min_speed_raw = Fixed::scale / 128;
constexpr std::int64_t max_leg_frames = std::int64_t{1} << 24;
constexpr std::int64_t min_acceleration_raw = Fixed::scale >> 12;
constexpr std::int64_t min_turn_raw = Fixed::scale / 128;

namespace wide = math::detail;

// The signed product of int64 factors in 192 bits; false on overflow.
[[nodiscard]] bool product(std::initializer_list<std::int64_t> factors, wide::SignedWide& result) noexcept {
    result = {wide::from_u64(1), false};
    for (const auto factor : factors) {
        if (wide::multiply_by_u64(result.magnitude, wide::unsigned_magnitude(factor), result.magnitude)) {
            return false;
        }
        result.negative = result.negative != (factor < 0);
    }
    if (result.magnitude.is_zero()) {
        result.negative = false;
    }
    return true;
}

// MV-30: a cubic Hermite from p0 to p0 + span_delta with end tangents m0 and m1 (raw), at
// `elapsed` of `span` (raw frames, 0 <= elapsed < span), evaluated exactly and rounded once:
// the offset from p0 and the velocity per frame. With tau = elapsed / span and rest = span -
// elapsed, offset = (e^2 (S + 2 rest) delta + e rest^2 m0 - e^2 rest m1) / S^3 and velocity =
// (6 e rest delta + rest (S - 3e) m0 + e (3e - 2S) m1) 2^24 / S^3.
[[nodiscard]] bool hermite(const std::int64_t elapsed, const std::int64_t span, const std::int64_t delta,
    const std::int64_t m0, const std::int64_t m1, std::int64_t& offset, std::int64_t& velocity) noexcept {
    const std::int64_t e = elapsed;
    const std::int64_t rest = span - elapsed;
    wide::UInt192 cube{};
    if (wide::multiply_by_u64(wide::multiply_u64(static_cast<std::uint64_t>(span), static_cast<std::uint64_t>(span)),
            static_cast<std::uint64_t>(span), cube)) {
        return false;
    }
    wide::SignedWide term;
    wide::SignedWide position{};
    if (!product({e, e, span + 2 * rest, delta}, term)) return false;
    position.add(term);
    if (!product({e, rest, rest, m0}, term)) return false;
    position.add(term);
    if (!product({-e, e, rest, m1}, term)) return false;
    position.add(term);
    wide::SignedWide rate{};
    if (!product({6, e, rest, delta, Fixed::scale}, term)) return false;
    rate.add(term);
    if (!product({rest, span - 3 * e, m0, Fixed::scale}, term)) return false;
    rate.add(term);
    if (!product({e, 3 * e - 2 * span, m1, Fixed::scale}, term)) return false;
    rate.add(term);
    return wide::rounded_divide_to_raw(position, cube, offset) && wide::rounded_divide_to_raw(rate, cube, velocity);
}

[[nodiscard]] bool within(const Fixed value, const std::int64_t low) noexcept {
    return value.raw() >= low && value.raw() <= rate_limit_raw;
}

[[nodiscard]] core::Diagnostic invalid(const std::string& message) {
    return detail::diagnostic(diagnostic_codes::invalid_setup, "motion table: " + message);
}

} // namespace

// MV-30: a straight leg at one speed is the same line at the same speed when it is cut into equal
// parts, so a leg longer than max_leg_frames is cut to stay in hermite()'s exact range.
void motion_detail::split_long_legs(Calc& calc, std::vector<PathNode>& nodes) {
    constexpr std::int64_t limit = max_leg_frames * Fixed::scale;
    for (std::size_t index = 0; index + 1 < nodes.size() && calc.ok(); ++index) {
        const PathNode from = nodes[index];
        const PathNode to = nodes[index + 1];
        const Fixed span = calc.sub(to.frame, from.frame);
        if (span.raw() <= limit || from.speed != to.speed || from.yaw != to.yaw) continue;
        const std::int64_t parts = (span.raw() + limit - 1) / limit;
        std::vector<PathNode> cuts;
        for (std::int64_t part = 1; part < parts; ++part) {
            const Fixed t = calc.div(whole(part), whole(parts));
            PathNode cut = from;
            cut.frame = calc.add(from.frame, calc.mul(span, t));
            cut.position.x = calc.add(from.position.x, calc.mul(calc.sub(to.position.x, from.position.x), t));
            cut.position.y = calc.add(from.position.y, calc.mul(calc.sub(to.position.y, from.position.y), t));
            cuts.push_back(cut);
        }
        nodes.insert(nodes.begin() + static_cast<std::ptrdiff_t>(index + 1), cuts.begin(), cuts.end());
        index += cuts.size();
    }
}

motion_detail::Straight motion_detail::plan_straight(Calc& calc, const MotionProfile& limits, PathNode from,
    const Vec3 end, const Fixed cap, const Fixed arrival) {
    Straight result;
    const auto dx = calc.sub(end.x, from.position.x);
    const auto dy = calc.sub(end.y, from.position.y);
    const auto length = calc.length(dx, dy);
    if (length.raw() <= 0 || cap.raw() <= 0 || arrival > cap) return result;
    const auto a = limits.acceleration;
    const auto b = limits.deceleration;
    const auto distance = [&](Fixed lo, Fixed hi, Fixed rate) {
        return calc.div(calc.mul(calc.sub(hi, lo), calc.add(hi, lo)), calc.mul(whole(2), rate));
    };
    const Fixed v = from.speed;
    const auto minimum = v > arrival ? distance(arrival, v, b) : distance(v, arrival, a);
    // Allow Q24 coordinate rounding at a tangency or braking boundary.
    if (minimum.raw() > length.raw() + 16) return result;
    const auto spare = std::max(Fixed{}, calc.sub(length, minimum));
    const auto base = std::max(v, arrival);
    const auto gain = calc.mul(spare, calc.div(calc.mul(whole(2), calc.mul(a, b)), calc.add(a, b)));
    const auto peak = std::min(cap, std::max(base, calc.sqrt(calc.add(calc.mul(base, base), gain))));
    if (!peak.raw()) return result;
    const auto ramp = peak > v ? distance(v, peak, a) : distance(peak, v, b);
    const auto brake = distance(arrival, peak, b);
    const auto cruise = peak == cap ? std::max(Fixed{}, calc.sub(calc.sub(length, ramp), brake)) : Fixed{};
    auto frame = from.frame;
    const auto append = [&](Fixed offset, Fixed duration, Fixed speed) {
        const auto next = calc.add(frame, duration);
        if (next <= frame) return;
        frame = next;
        const auto t = calc.div(offset, length);
        result.nodes[result.count++] = {frame, {calc.add(from.position.x, calc.mul(dx, t)),
            calc.add(from.position.y, calc.mul(dy, t)), from.position.z}, from.yaw, speed};
    };
    if (peak != v) append(ramp, calc.div(calc.abs(calc.sub(peak, v)), peak > v ? a : b), peak);
    if (cruise.raw()) append(calc.add(ramp, cruise), calc.div(cruise, peak), peak);
    if (peak > arrival) append(length, calc.div(calc.sub(peak, arrival), b), arrival);
    if (result.count) {
        result.nodes[result.count - 1].position = end;
        if (result.nodes[result.count - 1].speed != arrival) return Straight{};
    }
    return result;
}

// DEV-66. Reflect into the half-plane containing the destination. In local
// forward/lateral coordinates the circle centre is (lead, radius).
Fixed motion_detail::turning_speed(const MotionProfile& limits, const Vec3 start, const Fixed yaw,
    const Fixed speed, const Vec3 end) {
    if (limits.turning_floor.raw() <= 0) return {};
    Calc calc;
    const auto h = heading(calc, yaw);
    const auto dx = calc.sub(end.x, start.x);
    const auto dy = calc.sub(end.y, start.y);
    const auto along = calc.dot(dx, dy, h.x, h.y);
    const auto across = calc.abs(calc.dot(dx, dy, calc.neg(h.y), h.x));
    const auto top = limits.max_speed;
    const auto low = calc.mul(top, limits.turning_floor);
    if (!calc.ok() || low.raw() <= 0 || low > top) return {};
    if (along.raw() > 0 && calc.atan2_deg(across, along) < aligned_degrees
        && plan_straight(calc, limits, {{}, start, yaw, speed}, end, top, {}).count) return top;
    Fixed best{}, earliest{};
    for (int i = 0; i <= 18; ++i) {
        Calc c;
        const auto u = c.add(low, c.div(c.mul(c.sub(top, low), whole(i)), whole(18)));
        const auto rate = u >= speed ? limits.acceleration : limits.deceleration;
        const auto lead_time = c.div(c.abs(c.sub(speed, u)), rate);
        const auto lead = c.div(c.mul(c.add(u, speed), lead_time), whole(2));
        const auto radius = c.div(c.mul(u, whole(360)), c.mul(two_pi, limits.rate_of_turn));
        const auto x = c.sub(along, lead);
        const auto y = c.sub(across, radius);
        const auto d = c.length(x, y);
        if (!c.ok() || d <= radius) continue;
        // Take roots before multiplying to keep large map distances in range.
        const auto tangent = c.mul(c.sqrt(c.sub(d, radius)), c.sqrt(c.add(d, radius)));
        auto angle = c.add(c.atan2_deg(y, x), c.atan2_deg(radius, tangent));
        if (angle.raw() < 0) angle = c.add(angle, whole(360));
        const auto frames = c.add(lead_time, c.div(angle, limits.rate_of_turn));
        const auto leg = plan_straight(c, limits, {frames, {}, {}, u}, {tangent, {}, {}}, top, {});
        if (!c.ok() || !leg.count) continue;
        const auto arrival = leg.nodes[leg.count - 1].frame;
        if (!best.raw() || arrival <= earliest) {
            earliest = arrival;
            best = u;
        }
    }
    return best;
}

void motion_detail::finish_path(Calc& calc, const MotionProfile& profile, const Fixed theta, std::vector<PathNode>& nodes) {
    auto& last = nodes.back();
    const auto& previous = nodes[nodes.size() - 2];
    const Fixed arrival = last.speed;
    if (arrival.raw() == 0) {
        insert_helpers(calc, profile, theta, nodes);
        split_long_legs(calc, nodes);
        return;
    }
    const Fixed leg = calc.length(calc.sub(last.position.x, previous.position.x),
        calc.sub(last.position.y, previous.position.y));
    Fixed end_speed{};
    const Fixed spare = calc.sub(calc.mul(arrival, arrival), calc.mul(calc.mul(whole(2), profile.deceleration), leg));
    if (spare.raw() > 0) {
        end_speed = std::min(arrival, calc.sqrt(spare));
    }
    last.speed = end_speed;
    const Fixed braking = calc.div(calc.abs(calc.sub(calc.mul(arrival, arrival), calc.mul(end_speed, end_speed))),
        calc.mul(whole(2), profile.deceleration));
    const Fixed extra = calc.sub(calc.div(calc.sub(arrival, end_speed), profile.deceleration), calc.div(braking, arrival));
    if (extra.raw() > 0) {
        last.frame = calc.add(last.frame, extra);
    }

    insert_helpers(calc, profile, theta, nodes);
    split_long_legs(calc, nodes);
}

void motion_detail::insert_helpers(Calc& calc, const MotionProfile& profile, const Fixed theta, std::vector<PathNode>& nodes) {
    const Fixed straight = calc.cos_deg(theta);
    for (std::size_t index = 0; index + 1 < nodes.size() && calc.ok();) {
        const PathNode from = nodes[index];
        const PathNode to = nodes[index + 1];
        if (calc.abs(calc.sub(from.speed, to.speed)) <= still_speed) {
            ++index;
            continue;
        }
        const auto a = heading(calc, from.yaw);
        const auto b = heading(calc, to.yaw);
        if (calc.dot(a.x, a.y, b.x, b.y) < straight) {
            ++index;
            continue;
        }
        const bool faster = to.speed >= from.speed;
        const Fixed rate = faster ? profile.acceleration : profile.deceleration;
        const Fixed segment = calc.length(calc.sub(to.position.x, from.position.x), calc.sub(to.position.y, from.position.y));
        const Fixed change = calc.div(calc.abs(calc.sub(calc.mul(to.speed, to.speed), calc.mul(from.speed, from.speed))),
            calc.mul(whole(2), rate));
        if (!(calc.add(change, profile.acceleration) < segment)) {
            ++index;
            continue;
        }
        PathNode helper;
        helper.yaw = from.yaw;
        const Fixed remaining = calc.sub(segment, change);
        if (faster) {
            // Speed changes over the first `change` units, then holds (MV-19).
            const Fixed t = calc.div(change, segment);
            helper.position = {calc.add(from.position.x, calc.mul(calc.sub(to.position.x, from.position.x), t)),
                calc.add(from.position.y, calc.mul(calc.sub(to.position.y, from.position.y), t)), from.position.z};
            helper.speed = to.speed;
            helper.frame = calc.sub(to.frame, calc.div(remaining, to.speed));
        } else {
            // Speed holds, then changes over the last `change` units (MV-18).
            const Fixed t = calc.div(change, segment);
            helper.position = {calc.add(to.position.x, calc.mul(calc.sub(from.position.x, to.position.x), t)),
                calc.add(to.position.y, calc.mul(calc.sub(from.position.y, to.position.y), t)), from.position.z};
            helper.speed = from.speed;
            helper.frame = calc.add(from.frame, calc.div(remaining, from.speed));
        }
        nodes.insert(nodes.begin() + static_cast<std::ptrdiff_t>(index + 1), helper);
        index += 2;
    }
}


const MotionProfile* MotionTable::find(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(profiles.begin(), profiles.end(), type_id,
        [](const MotionProfile& profile, const TypeId id) { return profile.type_id < id; });
    return found != profiles.end() && found->type_id == type_id ? &*found : nullptr;
}

bool MotionTable::space_locomotor(const TypeId type_id) const noexcept {
    return std::binary_search(hyperspace_cancel_types.begin(), hyperspace_cancel_types.end(), type_id);
}

bool MotionTable::special_submit(const TypeId type_id) const noexcept {
    return std::binary_search(special_submit_types.begin(), special_submit_types.end(), type_id);
}

const Footprint* MotionTable::footprint(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(footprints.begin(), footprints.end(), type_id,
        [](const Footprint& footprint, const TypeId id) { return footprint.type_id < id; });
    return found != footprints.end() && found->type_id == type_id ? &*found : nullptr;
}

namespace {

std::string motion_decimal(const Fixed value) {
    const auto raw = value.raw();
    const auto magnitude = raw < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(raw)
                                   : static_cast<std::uint64_t>(raw);
    const auto scale = static_cast<std::uint64_t>(Fixed::scale);
    auto text = (raw < 0 ? std::string("-") : std::string{}) + std::to_string(magnitude / scale);
    auto remainder = magnitude % scale;
    if (remainder) text += '.';
    while (remainder) {
        remainder *= 10;
        text += static_cast<char>('0' + remainder / scale);
        remainder %= scale;
    }
    return text;
}

// #8608 / LSL-P1 (DEV-50): craft, squadron and hangar rows are clamped like ship rows, each to exactly what
// validate_squadron_table accepts, so a saturated read never refuses the battle content.
template <typename Clamp>
void normalize_squadrons(SquadronTable& table, core::LoadNoteBuffer& notes, const Clamp& clamp) {
    constexpr auto distance = max_motion_coordinate * Fixed::scale;
    constexpr auto rate = max_motion_rate * Fixed::scale;
    const auto row = [&](Fixed& value, const std::int64_t minimum, const std::int64_t maximum, const char* tag,
                         const std::string& object) {
        clamp(value, minimum, maximum, "EAWR-LOAD-0161", tag, object,
              "a squadron, craft or hangar value outside what the flight model holds is kept at its nearest edge", "LSL-P1");
    };
    const auto point = [&](Vec3& value, const char* tag, const std::string& object) {
        for (auto* component : {&value.x, &value.y, &value.z}) row(*component, -distance, distance, tag, object);
    };
    row(table.side_error_min, 0, rate, "FormationMinimumSideError", "motion rules");
    row(table.side_error_max, 0, rate, "FormationMaximumSideError", "motion rules");
    for (auto& craft : table.craft) {
        const auto object = std::to_string(craft.type_id);
        row(craft.max_speed, 1, rate, "Max_Speed", object);
        row(craft.min_speed, 0, rate, "Min_Speed", object);
        row(craft.rate_of_turn, 1, rate, "Max_Rate_Of_Turn", object);
        row(craft.lift, 0, rate, "Max_Lift", object);
        row(craft.thrust, 1, rate, "Max_Thrust", object);
        row(craft.roll_rate, 0, rate, "Max_Rate_Of_Roll", object);
        row(craft.arrival_extents.x, 0, distance, "Custom_Hard_XExtent", object);
        row(craft.arrival_extents.y, 0, distance, "Custom_Hard_YExtent", object);
        row(craft.strafe_distance, 0, distance, "Strafe_Distance", object);
        row(craft.follow_distance, 0, distance, "Minimum_Follow_Distance", object);
        row(craft.attack_distance, 0, distance, "Targeting_Max_Attack_Distance", object);
        row(craft.layer_z, -distance, distance, "Layer_Z_Adjust", object);
        row(craft.out_of_combat_defense, -max_out_of_combat_defense * Fixed::scale, Fixed::scale,
            "Out_Of_Combat_Defense_Adjustment", object);
        if (craft.spin_away) {
            row(craft.spin_away->chance, 0, Fixed::scale, "Spin_Away_On_Death_Chance", object);
            row(craft.spin_away->time, 0, max_spin_seconds * Fixed::scale, "Spin_Away_On_Death_Time", object);
        }
    }
    for (auto& squadron : table.squadrons) {
        const auto object = std::to_string(squadron.type_id);
        for (auto& offset : squadron.offsets) point(offset, "Squadron_Offsets", object);
        row(squadron.guard_chase_range, -distance, distance, "Guard_Chase_Range", object);
        row(squadron.idle_chase_range, -distance, distance, "Idle_Chase_Range", object);
        row(squadron.attack_move_response_range, -distance, distance, "Attack_Move_Response_Range", object);
        row(squadron.autonomous_move_extension_vs_attacker, -distance, distance,
            "Autonomous_Move_Extension_Vs_Attacker", object);
        row(squadron.formation_tolerance, 0, distance, "Squadron_Formation_Error_Tolerance", object);
        row(squadron.formation_deceleration, 0, distance, "OverrideDeceleration", object);
        row(squadron.formation_type_max_speed, 0, distance, "Max_Speed", object);
        row(squadron.formation_min_speed, 0, distance, "Min_Speed", object);
        if (squadron.formation_merge_max_speed) row(*squadron.formation_merge_max_speed, 0, distance, "Max_Speed", object);
    }
    const auto hangar = [&](SpawnerProfile& spawner) {
        const auto object = std::to_string(spawner.type_id);
        for (auto& bay : spawner.bays) {
            point(bay.position, "Attachment_Bone", object);
            point(bay.spawn_vector, "Attachment_Bone", object);
        }
        core::LoadNote note;
        note.code = "EAWR-LOAD-0161";
        note.object = object;
        note.tag = "Spawned_Squadron_Delay_Seconds";
        note.authored_value = std::to_string(spawner.delay_frames);
        note.retail = "LSL-P1";
        note.diagnostic_code = std::string(diagnostic_codes::invalid_setup);
        note.message = "a hangar delay above an hour is kept at an hour";
        spawner.delay_frames = core::clamp_note(spawner.delay_frames, std::uint32_t{0}, std::uint32_t{30U * 3600U},
            std::move(note), notes);
    };
    for (auto& spawner : table.spawners) hangar(spawner);
    for (auto& [key, spawner] : table.campaign_spawners) hangar(spawner);
    for (auto& [type, tiers] : table.tech_spawners)
        for (auto& spawner : tiers) hangar(spawner);
}

} // namespace

void normalize_motion(MotionTable& table, core::LoadNoteBuffer& notes) {
    const auto clamp = [&](Fixed& value, const std::int64_t minimum, const std::int64_t maximum,
                           const char* code, const char* tag, const std::string& object, const char* message,
                           const char* retail = nullptr) {
        if (value.raw() >= minimum && value.raw() <= maximum) return;
        core::LoadNote note;
        note.code = code;
        note.object = object;
        note.tag = tag;
        note.authored_value = motion_decimal(value);
        note.diagnostic_code = std::string(diagnostic_codes::invalid_setup);
        note.message = message;
        if (retail != nullptr) note.retail = retail;
        core::LoadNoteBuffer temporary;
        const auto effective = core::clamp_note(value.raw(), minimum, maximum, std::move(note), temporary);
        core::LoadNoteCollector collector;
        collector.merge(temporary);
        for (auto emitted : collector.snapshot()) {
            emitted.effective_value = motion_decimal(Fixed::from_raw(effective));
            notes.append(std::move(emitted));
        }
        value = Fixed::from_raw(effective);
    };
    const auto count = [&](auto& value, const std::uint64_t minimum, const std::uint64_t maximum,
                           const char* code, const char* tag, const char* message) {
        using T = std::remove_reference_t<decltype(value)>;
        core::LoadNote note;
        note.code = code;
        note.object = "motion rules";
        note.tag = tag;
        note.authored_value = std::to_string(value);
        note.diagnostic_code = std::string(diagnostic_codes::invalid_setup);
        note.message = message;
        value = core::clamp_note(value, static_cast<T>(minimum), static_cast<T>(maximum), std::move(note), notes);
    };
    clamp(table.nebula_disable_seconds, 0, 3600 * Fixed::scale, "EAWR-LOAD-0154",
          "Nebula_Ability_Disable_Time", "motion rules", "invalid nebula service content");
    clamp(table.squadrons.space_idle_speed, 0, rate_limit_raw, "EAWR-LOAD-0158", "SpaceIdleMovementSpeed",
          "motion rules", "the idle speed must be in [0, 1024]");
    // SMS-01: the multiplier scales script overrides at run time, so it must be positive and bounded like a rate.
    clamp(table.rules.speed_multiplier, 1, rate_limit_raw, "EAWR-LOAD-0155", "Object_Max_Speed_Multiplier_Space",
          "motion rules", "the space speed multiplier must be in (0, 1024]");
    normalize_squadrons(table.squadrons, notes, clamp);
    // An unbound table has no path rules to normalize; keep its identity unchanged.
    if (table.profiles.empty() && table.footprints.empty() && !table.avoidance) return;
    clamp(table.rules.arc_degrees, 1, max_motion_arc_degrees * Fixed::scale, "EAWR-LOAD-0151", "MaxRotationsSpace",
          "motion rules", "the arc angle must be in (0, 180] degrees");
    clamp(table.rules.expansion_distance, 1, coordinate_limit_raw, "EAWR-LOAD-0151", "XYExpansionDistanceSpace",
          "motion rules", "the expansion distance is out of range");
    count(table.rules.reevaluation_frames, 1, max_motion_reevaluation_frames,
          "EAWR-LOAD-0152", "MovementReevaluationFrameCount",
          "the reevaluation interval must be 1 to 65536 frames");
    clamp(table.rules.guard_range, 0, coordinate_limit_raw, "EAWR-LOAD-0153", "Space_Guard_Range",
          "motion rules", "the guard range is out of range");
    for (auto& profile : table.profiles) {
        const auto object = std::to_string(profile.type_id);
        const auto rate = [&](Fixed& value, const std::int64_t minimum, const char* tag) {
            clamp(value, minimum, rate_limit_raw, "EAWR-LOAD-0155", tag, object,
                  "speed must be in [1/128, 1024], rate of turn in [1/128, 1024], "
                  "acceleration and deceleration in [2^-12, 1024]");
        };
        rate(profile.max_speed, min_speed_raw, "Max_Speed");
        rate(profile.acceleration, min_acceleration_raw, "OverrideAcceleration");
        rate(profile.deceleration, min_acceleration_raw, "OverrideDeceleration");
        rate(profile.rate_of_turn, min_turn_raw, "Max_Rate_Of_Turn");
        clamp(profile.turn_in_place_slowdown, 1, INT64_MAX, "EAWR-LOAD-0156", "TurnInPlaceSlowdown",
              object, "the turn-in-place slowdown must be positive");
        clamp(profile.roll_rate, 0, rate_limit_raw, "EAWR-LOAD-0156", "Max_Rate_Of_Roll",
              object, "the roll rate must be in [0, 1024]");
    }
    for (auto& footprint : table.footprints) {
        const auto object = std::to_string(footprint.type_id);
        const auto extent = [&](Fixed& value, const char* tag) {
            clamp(value, 0, coordinate_limit_raw, "EAWR-LOAD-0157", tag, object,
                  "extents and radius must be in [0, 262144]");
        };
        extent(footprint.x_extent, "Custom_Hard_XExtent");
        extent(footprint.y_extent, "Custom_Hard_YExtent");
        extent(footprint.hull_sweep, "Scale_Factor");
        extent(footprint.hull_side, "Scale_Factor");
        extent(footprint.radius, "Custom_Soft_Footprint_Radius");
        for (auto* value : {&footprint.obstacle_offset.x, &footprint.obstacle_offset.y})
            clamp(*value, -coordinate_limit_raw, coordinate_limit_raw, "EAWR-LOAD-0157", "Space_Obstacle_Offset",
                  object, "obstacle offsets must be in [-262144, 262144]");
    }
    if (!table.avoidance) return;
    auto& rules = *table.avoidance;
    const auto rule = [&](Fixed& value, const std::int64_t minimum, const std::int64_t maximum, const char* tag) {
        clamp(value, minimum, maximum, "EAWR-LOAD-0158", tag, "motion rules", "avoidance rules are out of range");
    };
    rule(rules.max_rotations, Fixed::scale, max_avoidance_rotations * Fixed::scale, "MaxRotationsSpace");
    rule(rules.wait_speed, 1, Fixed::scale, "WaitOperatorSpeedCoefficient");
    rule(rules.wait_frames, 0, rate_limit_raw, "WaitOperatorBaseFrameTime");
    rule(rules.wait_cost, 0, rate_limit_raw, "WaitOperatorCostCoefficient");
    rule(rules.min_obstacle_cost, 1, rate_limit_raw, "MinObstacleCostSpace");
    // #9052: the clamp stays. The debug build asserts this coefficient is in (0, 1] when a space path search starts;
    // a release build divides by the raw value (0 with MinObstacleCostSpace 0 is 0/0, no defined search order).
    clamp(rules.path_cost_coefficient, 1, Fixed::scale, "EAWR-LOAD-0158", "CurrentPathCostCoefficientSpace", "motion rules",
        "avoidance rules are out of range", "debug build asserts CurrentPathCostCoefficientSpace in (0, 1] at search start");
    rule(rules.occupation_radius, 1, rate_limit_raw, "OccupationRadiusCoefficientSpace");
    rule(rules.failure_cutoff, 0, rate_limit_raw, "SpacePathFailureDistanceCutoffCoefficient");
    rule(rules.failure_expansions, 1, rate_limit_raw, "SpacePathFailureMaxExpansionsCoefficient");
    rule(rules.failure_rotation, 0, rate_limit_raw, "SpacePathFailureRotationExpansionIncrement");
    rule(rules.failure_forward, 0, rate_limit_raw, "SpacePathFailureForwardExpansionIncrement");
    rule(rules.destination_search_increment, 1, rate_limit_raw, "DestinationSearchRadiusIncrementSpace");
    rule(rules.off_map_penalty, 0, rate_limit_raw, "OffMapCostPenalty");
    const auto bounded_count = [&](auto& value, std::uint64_t maximum, const char* tag) {
        count(value, 1, maximum, "EAWR-LOAD-0158", tag, "avoidance rules are out of range");
    };
    bounded_count(rules.max_expansions, max_avoidance_expansions, "SpacePathfindMaxExpansions");
    bounded_count(rules.tries, max_avoidance_tries, "SpacePathingTries");
    bounded_count(rules.tracking_interval, max_avoidance_tracking_interval, "SpaceObjectTrackingInterval");
    bounded_count(rules.tracking_windows, max_avoidance_tracking_windows, "SpaceObjectTrackingTreeCount");
    bounded_count(rules.search_budget, UINT64_MAX, "search_budget");
    bounded_count(rules.search_delay, max_avoidance_search_delay, "search_delay");
    bounded_count(rules.search_slice, UINT64_MAX, "search_slice");
    // PC-08: keep the authored reevaluation interval unless it cannot admit even one slice.
    count(table.rules.reevaluation_frames, 2, max_motion_reevaluation_frames,
          "EAWR-LOAD-0159", "MovementReevaluationFrameCount",
          "search delay must be less than the reevaluation interval");
    count(rules.search_delay, 1, table.rules.reevaluation_frames - 1, "EAWR-LOAD-0159", "search_delay",
          "search delay must be less than the reevaluation interval");
    const Fixed outer = Fixed::from_raw(rules.destination_search_increment.raw()
        * (motion_detail::destination_search_rings - 1));
    const auto fits = [&](std::int64_t radius, Fixed occupation) {
        Calc calc;
        const auto points = motion_detail::ring_points(calc, outer, calc.mul(Fixed::from_raw(radius), occupation));
        return calc.ok() && points <= motion_detail::max_ring_points;
    };
    const auto minimum = [](std::int64_t high, const auto& predicate) {
        std::int64_t low = 1;
        while (low < high) {
            const auto middle = low + (high - low) / 2;
            if (predicate(middle)) high = middle;
            else low = middle + 1;
        }
        return low;
    };
    for (auto& footprint : table.footprints) {
        if (!footprint.obstacle && footprint.layer != SpaceLayer::static_object && footprint.layer != SpaceLayer::none) {
            Calc calc;
            const auto hull = calc.mul(calc.length(footprint.x_extent, footprint.y_extent), rules.occupation_radius);
            footprint.parking_room = std::max(hull, footprint.hull_sweep);
            clamp(footprint.parking_room, 0, coordinate_limit_raw, "EAWR-LOAD-0157", "OccupationRadiusCoefficientSpace",
                std::to_string(footprint.type_id), "parking room exceeds the movement coordinate limit");
        }
        if (footprint.radius.raw() == 0 || (footprint.layer == SpaceLayer::static_object && !footprint.locomotor
            && table.find(footprint.type_id) == nullptr)) continue;
        if (fits(footprint.radius.raw(), rules.occupation_radius)) continue;
        // If no positive radius in the coordinate range can fit, use the existing one-point
        // zero-radius search. Only this mover degrades; other units keep the authored coefficient.
        if (!fits(coordinate_limit_raw, rules.occupation_radius)) {
            clamp(footprint.radius, 0, 0, "EAWR-LOAD-0160", "Custom_Soft_Footprint_Radius",
                  std::to_string(footprint.type_id), "the radius is too small for the destination search");
            continue;
        }
        const auto radius = minimum(coordinate_limit_raw, [&](auto raw) { return fits(raw, rules.occupation_radius); });
        clamp(footprint.radius, radius, coordinate_limit_raw, "EAWR-LOAD-0160", "Custom_Soft_Footprint_Radius",
              std::to_string(footprint.type_id), "the radius is too small for the destination search");
    }
}

core::Result<MotionTable> prepare_motion(const MotionTable& source, core::LoadNoteBuffer& notes) {
    return core::normalize_owned_load_table(source, notes, normalize_motion, [](const MotionTable& table) {
        if (table.profiles.empty() && table.footprints.empty() && !table.avoidance) {
            if (auto multiplier = validate_speed_multiplier(table.rules.speed_multiplier); !multiplier) return multiplier;
            return validate_squadron_table(table.squadrons);
        }
        return validate_motion(table);
    });
}

core::Result<void> validate_motion(const MotionTable& table) {
    if (!std::is_sorted(table.hyperspace_cancel_types.begin(), table.hyperspace_cancel_types.end())
        || std::adjacent_find(table.hyperspace_cancel_types.begin(), table.hyperspace_cancel_types.end()) != table.hyperspace_cancel_types.end())
        return core::Result<void>::failure(invalid("invalid hyperspace cancel content"));
    if (!std::is_sorted(table.special_submit_types.begin(), table.special_submit_types.end())
        || std::adjacent_find(table.special_submit_types.begin(), table.special_submit_types.end()) != table.special_submit_types.end())
        return core::Result<void>::failure(invalid("invalid special submit content"));
    if (table.nebula_disable_seconds.raw() < 0 || table.nebula_disable_seconds.raw() > 3600 * math::Fixed::scale
        || !std::is_sorted(table.nebula_service_types.begin(), table.nebula_service_types.end())
        || std::adjacent_find(table.nebula_service_types.begin(), table.nebula_service_types.end()) != table.nebula_service_types.end()) {
        return core::Result<void>::failure(invalid("invalid nebula service content"));
    }
    if (!(table.rules.arc_degrees.raw() > 0 && table.rules.arc_degrees <= whole(max_motion_arc_degrees))) {
        return core::Result<void>::failure(invalid("the arc angle must be in (0, 180] degrees"));
    }
    if (!(table.rules.expansion_distance.raw() > 0 && table.rules.expansion_distance.raw() <= coordinate_limit_raw)) {
        return core::Result<void>::failure(invalid("the expansion distance is out of range"));
    }
    if (table.rules.reevaluation_frames == 0 || table.rules.reevaluation_frames > max_motion_reevaluation_frames) {
        return core::Result<void>::failure(invalid("the reevaluation interval must be 1 to 65536 frames"));
    }
    if (table.rules.guard_range.raw() < 0 || table.rules.guard_range.raw() > coordinate_limit_raw) {
        return core::Result<void>::failure(invalid("the guard range is out of range"));
    }
    if (auto multiplier = validate_speed_multiplier(table.rules.speed_multiplier); !multiplier) return multiplier;
    for (std::size_t index = 0; index < table.profiles.size(); ++index) {
        const auto& profile = table.profiles[index];
        const auto context = "type " + std::to_string(profile.type_id) + ": ";
        if (index != 0 && profile.type_id <= table.profiles[index - 1].type_id) {
            return core::Result<void>::failure(invalid(context + "type IDs must strictly increase"));
        }
        if (!within(profile.max_speed, min_speed_raw) || !within(profile.acceleration, min_acceleration_raw)
            || !within(profile.deceleration, min_acceleration_raw) || !within(profile.rate_of_turn, min_turn_raw)) {
            return core::Result<void>::failure(invalid(context
                + "speed must be in [1/128, 1024], rate of turn in [1/128, 1024], "
                  "acceleration and deceleration in [2^-12, 1024]"));
        }
        // MV-20: this is a positive duration scale, including authored factors below one.
        if (profile.turn_in_place_slowdown.raw() <= 0) {
            return core::Result<void>::failure(invalid(context + "the turn-in-place slowdown must be positive"));
        }
        // BK-06: the authored bank angle is unrestricted, including negative values.
        if (!within(profile.roll_rate, 0)) {
            return core::Result<void>::failure(
                invalid(context + "the roll rate must be in [0, 1024]"));
        }
    }
    for (std::size_t index = 0; index < table.footprints.size(); ++index) {
        const auto& footprint = table.footprints[index];
        const auto context = "footprint " + std::to_string(footprint.type_id) + ": ";
        if (index != 0 && footprint.type_id <= table.footprints[index - 1].type_id) {
            return core::Result<void>::failure(invalid(context + "type IDs must strictly increase"));
        }
        const auto in_range = [](const Fixed value) { return value.raw() >= 0 && value.raw() <= coordinate_limit_raw; };
        if (!in_range(footprint.x_extent) || !in_range(footprint.y_extent) || !in_range(footprint.radius)) {
            return core::Result<void>::failure(invalid(context + "extents and radius must be in [0, 262144]"));
        }
        if (footprint.obstacle_offset.x.raw() < -coordinate_limit_raw || footprint.obstacle_offset.x.raw() > coordinate_limit_raw
            || footprint.obstacle_offset.y.raw() < -coordinate_limit_raw || footprint.obstacle_offset.y.raw() > coordinate_limit_raw) {
            return core::Result<void>::failure(invalid(context + "obstacle offsets must be in [-262144, 262144]"));
        }
    }
    if (const auto& rules = table.avoidance) {
        const auto positive = [](const Fixed value) { return value.raw() > 0 && value.raw() <= rate_limit_raw; };
        // #4992: Alliance at War authors zero for the wait leg frame time and cost; a negative one stays refused.
        const auto non_negative = [](const Fixed value) { return value.raw() >= 0 && value.raw() <= rate_limit_raw; };
        if (!(rules->max_rotations >= whole(1) && rules->max_rotations <= whole(max_avoidance_rotations))
            || !positive(rules->wait_speed)
            || rules->wait_speed > whole(1) || !non_negative(rules->wait_frames) || !non_negative(rules->wait_cost)
            || !positive(rules->min_obstacle_cost) || !positive(rules->path_cost_coefficient)
            || rules->path_cost_coefficient > whole(1) || !positive(rules->occupation_radius)
            || rules->failure_cutoff.raw() < 0 || rules->failure_cutoff.raw() > rate_limit_raw
            || !positive(rules->failure_expansions) || rules->failure_rotation.raw() < 0
            || rules->failure_rotation.raw() > rate_limit_raw || rules->failure_forward.raw() < 0
            || rules->failure_forward.raw() > rate_limit_raw || rules->max_expansions == 0
            || rules->max_expansions > max_avoidance_expansions || rules->tries == 0 || rules->tries > max_avoidance_tries
            || rules->tracking_interval == 0 || rules->tracking_interval > max_avoidance_tracking_interval
            || rules->tracking_windows == 0
            || rules->tracking_windows > max_avoidance_tracking_windows || !positive(rules->destination_search_increment)
            || rules->search_budget == 0 || rules->search_delay == 0 || rules->search_delay > max_avoidance_search_delay
            || rules->search_slice == 0) {
            return core::Result<void>::failure(invalid("avoidance rules are out of range"));
        }
        // PC-08: a sliced search must land before the approach can be reevaluated.
        if (rules->search_delay >= table.rules.reevaluation_frames) {
            return core::Result<void>::failure(invalid("search delay must be less than the reevaluation interval"));
        }
        // FoC floors neither the soft radius nor OccupationRadiusCoefficientSpace: a one-raw-unit
        // radius would put billions of points on a destination search ring. A footprint whose outer
        // ring would exceed max_ring_points is rejected. FoC's smallest soft radius (the corvette's
        // 41.822) puts 245 points there at the 50-unit increment; a radius under about 1.25 is rejected.
        const Fixed outer = Fixed::from_raw(rules->destination_search_increment.raw() * (motion_detail::destination_search_rings - 1));
        for (const auto& footprint : table.footprints) {
            // AV-01, AV-19: static blockers are queried, never destination-search subjects.
            if (footprint.layer == SpaceLayer::static_object && !footprint.locomotor
                && table.find(footprint.type_id) == nullptr) continue;
            Calc calc;
            const auto points = motion_detail::ring_points(calc, outer, calc.mul(footprint.radius, rules->occupation_radius));
            if (!calc.ok() || points > motion_detail::max_ring_points) {
                return core::Result<void>::failure(invalid("footprint " + std::to_string(footprint.type_id)
                    + ": the radius is too small for the destination search"));
            }
        }
    }
    return validate_squadron_table(table.squadrons);
}

core::Result<void> validate_speed_multiplier(const Fixed multiplier) {
    if (!within(multiplier, 1)) return core::Result<void>::failure(invalid("the space speed multiplier must be in (0, 1024]"));
    return core::Result<void>::success();
}

Fixed normalized_max_speed(const Fixed speed) noexcept {
    return Fixed::from_raw(std::clamp(speed.raw(), min_speed_raw, rate_limit_raw));
}

core::Result<MotionProfile> scaled_profile(const MotionProfile& profile, const Fixed speed_factor) {
    if (speed_factor == whole(1)) {
        return core::Result<MotionProfile>::success(profile);
    }
    Calc calc;
    MotionProfile scaled = profile;
    scaled.max_speed = calc.mul(profile.max_speed, speed_factor);
    scaled.acceleration = calc.mul(profile.acceleration, speed_factor);
    scaled.deceleration = calc.mul(profile.deceleration, speed_factor);
    if (!calc.ok()) {
        return core::Result<MotionProfile>::failure(calc.error("motion speed factor"));
    }
    return core::Result<MotionProfile>::success(scaled);
}

core::Result<MotionState> plan_move(const MotionProfile& profile, const MotionRules& rules, const std::uint64_t tick,
    const Vec3 position, const Fixed yaw, const Fixed speed, const Vec3 target) {
    MotionState state;
    if (!within_coordinates(position) || !within_coordinates(target) || !within(profile.max_speed, min_speed_raw)
        || !within(profile.acceleration, min_acceleration_raw) || !within(profile.deceleration, min_acceleration_raw)
        || !within(profile.rate_of_turn, min_turn_raw) || !within(speed, 0) || tick > max_ticks) {
        return core::Result<MotionState>::success(state);
    }
    Calc calc;
    const Fixed tx = target.x;
    const Fixed ty = target.y;
    const Fixed z = position.z; // a move stays in the unit's layer (MV-11)
    const Fixed dx = calc.sub(tx, position.x);
    const Fixed dy = calc.sub(ty, position.y);
    if (dx.raw() == 0 && dy.raw() == 0) {
        return core::Result<MotionState>::success(state);
    }
    const Fixed start_yaw = clamp180(yaw);
    state.kind = MotionKind::path;
    state.start_tick = tick;
    state.start_position = position;
    state.start_yaw = start_yaw;
    state.start_speed = speed;
    state.target = target;
    auto& nodes = state.nodes;
    nodes.push_back({whole(static_cast<std::int64_t>(tick)), position, start_yaw, speed});

    const auto turn = motion_detail::turning_speed(profile, position, yaw, speed, target);
    const Fixed vmax = turn.raw() ? turn : profile.max_speed;
    const Fixed length = calc.length(dx, dy);
    if (profile.turning_floor.raw() && length < whole(40)) return core::Result<MotionState>::success(MotionState{});

    // MV-12: a target inside the planner's start cell gets a direct two-node path.
    Fixed cell = rules.expansion_distance;
    if (length < calc.mul(whole(2), cell)) {
        cell = std::max(min_expansion_distance, calc.div(length, whole(2)));
    }
    cell = std::max(cell, vmax);
    const Fixed cell_limit = calc.mul(whole(2), cell);
    if (!turn.raw() && dx.raw() >= 0 && dy.raw() >= 0 && calc.mul(whole(3), dx) < cell_limit && calc.mul(whole(3), dy) < cell_limit) {
        nodes.push_back({calc.add(nodes.front().frame, calc.div(length, vmax)), {tx, ty, z}, calc.atan2_deg(dy, dx), Fixed{}});
        if (!calc.ok()) {
            return core::Result<MotionState>::failure(calc.error("move plan"));
        }
        return core::Result<MotionState>::success(std::move(state));
    }

    Fixed frame = nodes.front().frame;
    Fixed x = position.x;
    Fixed y = position.y;
    Fixed psi = start_yaw;
    Fixed v = speed;

    // MV-13: reach full speed on a straight line along the current yaw first.
    const bool direct = turn.raw() && calc.abs(clamp180(calc.sub(calc.atan2_deg(dy, dx), psi))) < aligned_degrees
        && motion_detail::plan_straight(calc, profile, nodes.back(), {tx, ty, z}, profile.max_speed, {}).count;
    if (v != vmax && !direct) {
        const bool faster = v < vmax;
        const Fixed rate = faster ? profile.acceleration : profile.deceleration;
        const Fixed change = calc.abs(calc.sub(vmax, v));
        const Fixed distance = calc.div(calc.mul(change, calc.add(vmax, v)), calc.mul(whole(2), rate));
        const auto u = heading(calc, psi);
        x = calc.add(x, calc.mul(u.x, distance));
        y = calc.add(y, calc.mul(u.y, distance));
        frame = calc.add(frame, calc.div(change, rate));
        v = vmax;
        nodes.push_back({frame, {x, y, z}, psi, v});
    }

    // MV-14 to MV-17: arcs of the rule angle toward the target, then the tangent match.
    const Fixed theta = rules.arc_degrees;
    const Fixed rot = profile.rate_of_turn;
    const Fixed radius = calc.div(calc.mul(vmax, whole(360)), calc.mul(two_pi, rot));
    const Fixed arc_frames = calc.div(theta, rot);
    const Fixed chord = calc.mul(calc.mul(whole(2), radius), calc.sin_deg(calc.div(theta, whole(2))));
    for (int step = 0; step < max_arc_steps && calc.ok(); ++step) {
        const Fixed to_x = calc.sub(tx, x);
        const Fixed to_y = calc.sub(ty, y);
        if (to_x.raw() == 0 && to_y.raw() == 0) {
            break;
        }
        const Fixed diff = clamp180(calc.sub(calc.atan2_deg(to_y, to_x), psi));
        if (calc.abs(diff) < aligned_degrees) {
            break; // MV-16: dead ahead, fly straight
        }
        const std::int64_t side = diff.raw() >= 0 ? 1 : -1;
        const auto u = heading(calc, psi);
        const Fixed normal_x = side > 0 ? calc.neg(u.y) : u.y;
        const Fixed normal_y = side > 0 ? u.x : calc.neg(u.x);
        const Fixed centre_x = calc.add(x, calc.mul(normal_x, radius));
        const Fixed centre_y = calc.add(y, calc.mul(normal_y, radius));
        const Fixed off_x = calc.sub(centre_x, tx);
        const Fixed off_y = calc.sub(centre_y, ty);
        const Fixed centre_distance = calc.length(off_x, off_y);
        if (centre_distance <= radius) {
            // MV-17: the target is inside the turn circle; fly straight until it is outside.
            const Fixed reach = calc.add(radius, circle_margin);
            const Fixed along = calc.dot(off_x, off_y, u.x, u.y);
            const Fixed inside = calc.mul(calc.sub(centre_distance, reach), calc.add(centre_distance, reach));
            const Fixed leg = calc.add(calc.neg(along), calc.sqrt(calc.sub(calc.mul(along, along), inside)));
            x = calc.add(x, calc.mul(u.x, leg));
            y = calc.add(y, calc.mul(u.y, leg));
            frame = calc.add(frame, calc.div(leg, v));
            nodes.push_back({frame, {x, y, z}, psi, v});
            continue;
        }
        if (calc.abs(diff) <= theta) {
            // MV-15: turn on the circle to the tangent that points at the target.
            const Fixed ratio = calc.div(radius, centre_distance);
            const Fixed opening = calc.atan2_deg(calc.sqrt(calc.sub(whole(1), calc.mul(ratio, ratio))), ratio);
            const Fixed toward = calc.atan2_deg(calc.neg(off_y), calc.neg(off_x));
            const Fixed phi = side > 0 ? calc.sub(toward, opening) : calc.add(toward, opening);
            const Fixed touch_x = calc.add(centre_x, calc.mul(radius, calc.cos_deg(phi)));
            const Fixed touch_y = calc.add(centre_y, calc.mul(radius, calc.sin_deg(phi)));
            const Fixed head = calc.atan2_deg(calc.sub(ty, touch_y), calc.sub(tx, touch_x));
            frame = calc.add(frame, calc.div(calc.abs(clamp180(calc.sub(head, psi))), rot));
            x = touch_x;
            y = touch_y;
            psi = head;
            nodes.push_back({frame, {x, y, z}, psi, v});
            break;
        }
        // MV-14: one arc step of the rule angle toward the target.
        const Fixed half_turn = side > 0 ? calc.add(psi, calc.div(theta, whole(2))) : calc.sub(psi, calc.div(theta, whole(2)));
        x = calc.add(x, calc.mul(chord, calc.cos_deg(half_turn)));
        y = calc.add(y, calc.mul(chord, calc.sin_deg(half_turn)));
        psi = clamp180(side > 0 ? calc.add(psi, theta) : calc.sub(psi, theta));
        frame = calc.add(frame, arc_frames);
        nodes.push_back({frame, {x, y, z}, psi, v});
    }
    // MV-16: the final straight leg to the target.
    const Fixed leg = calc.length(calc.sub(tx, x), calc.sub(ty, y));
    if (turn.raw()) {
        const auto tail = motion_detail::plan_straight(calc, profile, nodes.back(), {tx, ty, z}, profile.max_speed, {});
        if (!tail.count) {
            // The stepped arc can leave less braking room than the scoring tangent.
            auto fallback = profile;
            fallback.turning_floor = {};
            return plan_move(fallback, rules, tick, position, yaw, speed, target);
        }
        nodes.insert(nodes.end(), tail.nodes, tail.nodes + tail.count);
    } else {
        frame = calc.add(frame, calc.div(leg, v));
        nodes.push_back({frame, {tx, ty, z}, psi, v});
    }
    if (turn.raw()) motion_detail::split_long_legs(calc, nodes);
    else motion_detail::finish_path(calc, profile, rules.arc_degrees, nodes);
    if (!calc.ok()) {
        return core::Result<MotionState>::failure(calc.error("move plan"));
    }
    return core::Result<MotionState>::success(std::move(state));
}

core::Result<MotionState> plan_face(const MotionProfile& profile, const std::uint64_t tick, const Vec3 position,
    const Fixed yaw, const Vec3 target) {
    MotionState state;
    if (!within_coordinates(position) || !within_coordinates(target) || !within(profile.rate_of_turn, min_turn_raw)
        || tick > max_ticks) {
        return core::Result<MotionState>::success(state);
    }
    Calc calc;
    const Fixed dx = calc.sub(target.x, position.x);
    const Fixed dy = calc.sub(target.y, position.y);
    if (dx.raw() == 0 && dy.raw() == 0) {
        return core::Result<MotionState>::success(state);
    }
    const Fixed head = clamp180(calc.atan2_deg(dy, dx));
    if (!calc.ok()) {
        return core::Result<MotionState>::failure(calc.error("turn plan"));
    }
    auto plan = plan_face_yaw(profile, tick, position, yaw, head);
    if (plan) plan.value().target = target;
    return plan;
}

core::Result<MotionState> plan_face_yaw(const MotionProfile& profile, const std::uint64_t tick, const Vec3 position,
    const Fixed yaw, const Fixed final_yaw) {
    MotionState state;
    if (!within_coordinates(position) || !within(profile.rate_of_turn, min_turn_raw) || tick > max_ticks) {
        return core::Result<MotionState>::success(state);
    }
    Calc calc;
    const Fixed start_yaw = clamp180(yaw);
    const Fixed head = clamp180(final_yaw);
    const Fixed turn = calc.abs(clamp180(calc.sub(head, start_yaw)));
    const Fixed start = whole(static_cast<std::int64_t>(tick));
    // MV-20: turning in place takes the turn over the rate of turn, times the layer's slowdown.
    const Fixed duration = calc.mul(calc.div(turn, profile.rate_of_turn), profile.turn_in_place_slowdown);
    if (!calc.ok()) {
        return core::Result<MotionState>::failure(calc.error("turn plan"));
    }
    state.kind = MotionKind::turn;
    state.start_tick = tick;
    state.start_position = position;
    state.start_yaw = start_yaw;
    state.target = position;
    state.nodes.push_back({start, position, start_yaw, Fixed{}});
    state.nodes.push_back({calc.add(start, duration), position, head, Fixed{}});
    if (!calc.ok()) {
        return core::Result<MotionState>::failure(calc.error("turn plan"));
    }
    return core::Result<MotionState>::success(std::move(state));
}

core::Result<MotionSample> sample_motion(
    const MotionState& state, const std::uint64_t tick, const Vec3 position, const Fixed yaw) {
    MotionSample sample{position, yaw, Fixed{}, true};
    if (state.kind == MotionKind::none || state.nodes.size() < 2) {
        return core::Result<MotionSample>::success(sample);
    }
    Calc calc;
    const Fixed now = whole(static_cast<std::int64_t>(tick));
    const auto& nodes = state.nodes;
    if (state.kind == MotionKind::turn) {
        const auto& from = nodes.front();
        const auto& to = nodes.back();
        if (now >= to.frame) {
            sample.yaw = to.yaw; // MV-21: the turn ends exactly on the target yaw
            return core::Result<MotionSample>::success(sample);
        }
        const Fixed span = calc.sub(to.frame, from.frame);
        const Fixed t = std::max(Fixed{}, calc.div(calc.sub(now, from.frame), span));
        sample.yaw = clamp180(calc.add(from.yaw, calc.mul(clamp180(calc.sub(to.yaw, from.yaw)), t)));
        sample.finished = false;
        if (!calc.ok()) {
            return core::Result<MotionSample>::failure(calc.error("turn sample"));
        }
        return core::Result<MotionSample>::success(sample);
    }
    std::size_t index = 0;
    while (index + 1 < nodes.size() && nodes[index + 1].frame <= now) {
        ++index;
    }
    if (index + 1 >= nodes.size()) {
        return core::Result<MotionSample>::success(sample); // MV-32: no snap to the last node
    }
    const auto& a = nodes[index];
    const auto& b = nodes[index + 1];
    const Fixed span = calc.sub(b.frame, a.frame);
    const Fixed t = std::max(Fixed{}, calc.div(calc.sub(now, a.frame), span));
    sample.finished = false;
    if (a.position.x == b.position.x && a.position.y == b.position.y) {
        sample.position = {a.position.x, a.position.y, position.z};
        sample.yaw = clamp180(calc.add(a.yaw, calc.mul(clamp180(calc.sub(b.yaw, a.yaw)), t)));
    } else {
        // MV-30: cubic Hermite between the nodes, tangents yaw * speed * frame span.
        const auto ha = heading(calc, a.yaw);
        const auto hb = heading(calc, b.yaw);
        const Fixed ma = calc.mul(a.speed, span);
        const Fixed mb = calc.mul(b.speed, span);
        const Fixed span_x = calc.sub(b.position.x, a.position.x);
        const Fixed span_y = calc.sub(b.position.y, a.position.y);
        const std::int64_t elapsed = std::max<std::int64_t>(0, calc.sub(now, a.frame).raw());
        std::int64_t offset_x{};
        std::int64_t offset_y{};
        std::int64_t rate_x{};
        std::int64_t rate_y{};
        if (!hermite(elapsed, span.raw(), span_x.raw(), calc.mul(ha.x, ma).raw(), calc.mul(hb.x, mb).raw(), offset_x, rate_x)
            || !hermite(elapsed, span.raw(), span_y.raw(), calc.mul(ha.y, ma).raw(), calc.mul(hb.y, mb).raw(), offset_y,
                rate_y)) {
            return core::Result<MotionSample>::failure(calc.error("path sample exceeds the exact arithmetic range"));
        }
        sample.position.x = calc.add(a.position.x, Fixed::from_raw(offset_x));
        sample.position.y = calc.add(a.position.y, Fixed::from_raw(offset_y));
        sample.position.z = position.z;
        const Fixed vx = Fixed::from_raw(rate_x);
        const Fixed vy = Fixed::from_raw(rate_y);
        sample.speed = calc.length(vx, vy);
        if (sample.speed > still_speed) {
            sample.yaw = calc.atan2_deg(vy, vx); // MV-31
        }
    }
    if (!calc.ok()) {
        return core::Result<MotionSample>::failure(calc.error("path sample"));
    }
    return core::Result<MotionSample>::success(sample);
}

core::Result<Fixed> bank_roll(const MotionProfile& profile, const Fixed roll, const Fixed yaw_before, const Fixed yaw_after) {
    if (profile.bank_angle.raw() == 0) {
        return core::Result<Fixed>::success(Fixed{});
    }
    Calc calc;
    // BK-06: read the current roll in (-180, 180], preserving the stock fast path.
    Fixed current_roll = roll;
    if (roll <= whole(-180) || roll > whole(180)) {
        auto raw = roll.raw() % (360 * Fixed::scale);
        if (raw <= -180 * Fixed::scale) raw += 360 * Fixed::scale;
        if (raw > 180 * Fixed::scale) raw -= 360 * Fixed::scale;
        current_roll = Fixed::from_raw(raw);
    }
    // BK-02: the share of the rate of turn this frame used sets the bank; half the rate or more
    // banks fully. A left turn (yaw growing) lowers the left side: the roll goes negative.
    const Fixed turn = clamp180(calc.sub(yaw_after, yaw_before));
    const Fixed share = std::min(whole(1), calc.div(calc.abs(turn), profile.rate_of_turn));
    const Fixed depth = share < Fixed::from_raw(Fixed::scale / 2) ? calc.mul(whole(2), share) : whole(1);
    Fixed target = calc.mul(profile.bank_angle, depth);
    if (turn.raw() >= 0) {
        target = calc.neg(target);
    }
    // BK-03: the roll eases in, at the roll rate times the remaining gap over the bank angle,
    // never below a tenth of the rate, and stops on the target.
    const Fixed gap = calc.abs(calc.sub(target, current_roll));
    const Fixed step = calc.mul(profile.roll_rate, std::clamp(calc.div(gap, profile.bank_angle), min_roll_share, whole(1)));
    Fixed result = current_roll;
    if (current_roll < target) {
        result = std::min(calc.add(current_roll, step), target);
    } else if (target < current_roll) {
        result = std::max(calc.sub(current_roll, step), target);
    }
    if (!calc.ok()) {
        return core::Result<Fixed>::failure(calc.error("bank roll"));
    }
    return core::Result<Fixed>::success(result);
}

core::Result<Fixed> level_roll(const MotionProfile& profile, const Fixed roll) {
    Calc calc;
    Fixed result = roll;
    if (roll.raw() > 0) {
        result = std::max(calc.sub(roll, profile.roll_rate), Fixed{});
    } else if (roll.raw() < 0) {
        result = std::min(calc.add(roll, profile.roll_rate), Fixed{});
    }
    if (!calc.ok()) {
        return core::Result<Fixed>::failure(calc.error("level roll"));
    }
    return core::Result<Fixed>::success(result);
}

core::Result<math::Quat> banked_rotation(const math::Quat heading, const Fixed roll_degrees) {
    if (roll_degrees.raw() == 0) {
        return core::Result<math::Quat>::success(heading);
    }
    Calc calc;
    const Fixed half = calc.div(clamp180(roll_degrees), whole(720));
    if (!calc.ok()) {
        return core::Result<math::Quat>::failure(calc.error("bank rotation"));
    }
    const auto roll = math::normalize(math::Quat{math::sin_turn(half), Fixed{}, Fixed{}, math::cos_turn(half)});
    if (!roll) {
        return core::Result<math::Quat>::failure(roll.error());
    }
    // BK-05: roll about the unit's own forward axis, after its heading (FoC's Rz * Rx).
    const auto rolled = math::compose(heading, roll.value());
    if (!rolled) {
        return core::Result<math::Quat>::failure(rolled.error());
    }
    return math::normalize(rolled.value());
}

core::Result<Fixed> yaw_degrees(const math::Quat rotation) {
    const auto matrix = math::to_matrix(rotation, Vec3{});
    if (!matrix) {
        return core::Result<Fixed>::failure(matrix.error());
    }
    const auto turns = math::atan2_turn(matrix.value().rows[1][0], matrix.value().rows[0][0]);
    if (!turns) {
        return core::Result<Fixed>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
            turns.error().message + " (heading of a rotation with no planar part)"));
    }
    return core::Result<Fixed>::success(clamp180(Fixed::from_raw(turns.value().raw() * 360)));
}

core::Result<math::Quat> yaw_rotation(const Fixed yaw) {
    Calc calc;
    const Fixed half = calc.div(clamp180(yaw), whole(720));
    if (!calc.ok()) {
        return core::Result<math::Quat>::failure(calc.error("yaw rotation"));
    }
    return math::normalize(math::Quat{Fixed{}, Fixed{}, math::sin_turn(half), math::cos_turn(half)});
}

core::Result<Fixed> planar_bearing(const Vec3 from, const Vec3 to) {
    Calc calc;
    const Fixed dx = calc.sub(to.x, from.x);
    const Fixed dy = calc.sub(to.y, from.y);
    if (calc.ok() && dx.raw() == 0 && dy.raw() == 0) {
        return core::Result<Fixed>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
            "bearing between points with the same XY"));
    }
    const Fixed head = clamp180(calc.atan2_deg(dy, dx));
    if (!calc.ok()) return core::Result<Fixed>::failure(calc.error("bearing"));
    return core::Result<Fixed>::success(head);
}

Fixed wrap_degrees(const Fixed degrees) noexcept { return clamp180(degrees); }

std::string_view to_string(const MotionKind kind) noexcept {
    switch (kind) {
    case MotionKind::none:
        return "none";
    case MotionKind::path:
        return "path";
    case MotionKind::turn:
        return "turn";
    }
    return "unknown";
}

} // namespace eawr::sim::tactical
