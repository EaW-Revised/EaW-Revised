#include "combat_internal.hpp"
#include "session_impl.hpp"
#include "session_land_internal.hpp"

#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/motion.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace eawr::sim::tactical {
namespace {

using math::Fixed;

constexpr std::uint32_t land_strike_slot = 0xfffe001dU; // LC-64/67: a bombardment's keyed draws

// LC-67: the synchronised float draw: one 15-bit draw spread linearly from `low` to `high`.
[[nodiscard]] Fixed spread(CombatRandom& random, const Fixed low, const Fixed high) noexcept {
    const auto step = static_cast<std::int64_t>(random.uniform(0, 32767));
    return Fixed::from_raw(low.raw() + (high.raw() - low.raw()) * step / 32767);
}

// Fixed arithmetic that remembers its first overflow, so a long formula is checked once.
struct Calc {
    bool ok{true};
    Fixed add(const Fixed a, const Fixed b) { Fixed r; ok = math::try_add(a, b, r) && ok; return r; }
    Fixed sub(const Fixed a, const Fixed b) { Fixed r; ok = math::try_subtract(a, b, r) && ok; return r; }
    Fixed mul(const Fixed a, const Fixed b) { Fixed r; ok = math::try_multiply(a, b, r) && ok; return r; }
    Fixed div(const Fixed a, const Fixed b) { Fixed r; ok = math::try_divide(a, b, r) && ok; return r; }
    Fixed root(const Fixed a) { Fixed r; ok = math::try_sqrt(a, r) && ok; return r; }
    Fixed hypot(const Fixed x, const Fixed y) { return root(add(mul(x, x), mul(y, y))); }
    Fixed hypot(const Fixed x, const Fixed y, const Fixed z) { return root(add(add(mul(x, x), mul(y, y)), mul(z, z))); }
    Fixed degrees(const Fixed turns) { return mul(turns, Fixed::from_raw(360 * Fixed::scale)); }
    Fixed turns(const Fixed degrees) { return div(degrees, Fixed::from_raw(360 * Fixed::scale)); }
};

[[nodiscard]] core::Result<void> overflow(const std::string_view what) {
    return core::Result<void>::failure(detail::diagnostic(math::diagnostic_codes::overflow,
        "land bombing run " + std::string(what) + " overflows"));
}

struct Point2 { Fixed x, y; };

// LC-60: the two segments' line crossing, written whenever they are not parallel; true only when it lies on both segments.
bool segments_cross(Calc& c, const Point2 a0, const Point2 a1, const Point2 b0, const Point2 b1, Point2& point) {
    const auto ax = c.sub(a1.x, a0.x), ay = c.sub(a1.y, a0.y);
    const auto bx = c.sub(b1.x, b0.x), by = c.sub(b1.y, b0.y);
    const auto abx = c.sub(a0.x, b0.x), aby = c.sub(a0.y, b0.y);
    const auto denominator = c.sub(c.mul(ax, by), c.mul(bx, ay));
    if (denominator == Fixed{}) return false;
    const auto t = c.div(c.sub(c.mul(bx, aby), c.mul(abx, by)), denominator);
    const auto u = c.div(c.sub(c.mul(ax, aby), c.mul(abx, ay)), denominator);
    point = {c.add(c.mul(ax, t), a0.x), c.add(c.mul(ay, t), a0.y)};
    const auto one = Fixed::from_raw(Fixed::scale);
    return t >= Fixed{} && t <= one && u >= Fixed{} && u <= one;
}

[[nodiscard]] Fixed ground_at(const LandTerrain& terrain, const Fixed x, const Fixed y) {
    return terrain.height_at(x, y).value_or(Fixed{});
}

// LC-60: the run path. A line from the camera box's centre through the target leaves the box at the exit, and the line the
// other way from the centre gives the entry on the opposite edge; each end sits on the terrain. Both far points lie the length
// of the centre vector itself from the centre. A line that meets no edge enters at the origin.
std::pair<math::Vec3, math::Vec3> run_path(Calc& c, const LandBombingRules& rules, const LandTerrain& terrain,
    const math::Vec3& target) {
    const auto& low = rules.box_min;
    const auto& high = rules.box_max;
    const Point2 centre{Fixed::from_raw((low.x.raw() + high.x.raw()) / 2), Fixed::from_raw((low.y.raw() + high.y.raw()) / 2)};
    const auto centre_z = Fixed::from_raw((low.z.raw() + high.z.raw()) / 2);
    const auto reach = c.hypot(centre.x, centre.y, centre_z);
    const auto beyond = [&](Fixed dx, Fixed dy) {
        if (const auto length = c.hypot(dx, dy); length > Fixed{}) { dx = c.div(dx, length); dy = c.div(dy, length); }
        return Point2{c.add(centre.x, c.mul(reach, dx)), c.add(centre.y, c.mul(reach, dy))};
    };
    const auto ahead = beyond(c.sub(target.x, centre.x), c.sub(target.y, centre.y));
    const auto behind = beyond(c.sub(centre.x, target.x), c.sub(centre.y, target.y));
    Point2 exit{}, entry{};
    const Point2 lower_left{low.x, low.y}, upper_left{low.x, high.y}, upper_right{high.x, high.y}, lower_right{high.x, low.y};
    if (segments_cross(c, centre, ahead, lower_left, upper_left, exit)) {
        segments_cross(c, centre, behind, upper_right, lower_right, entry);
    } else if (segments_cross(c, centre, ahead, upper_left, upper_right, exit)) {
        segments_cross(c, centre, behind, lower_left, lower_right, entry);
    } else if (segments_cross(c, centre, ahead, upper_right, lower_right, exit)) {
        segments_cross(c, centre, behind, lower_left, upper_left, entry);
    } else if (segments_cross(c, centre, ahead, lower_right, lower_left, exit)) {
        segments_cross(c, centre, behind, upper_right, upper_left, entry);
    }
    return {math::Vec3{entry.x, entry.y, ground_at(terrain, entry.x, entry.y)},
        math::Vec3{exit.x, exit.y, ground_at(terrain, exit.x, exit.y)}};
}

// LC-60: the authored formation offsets of a run's three bombers and their markers, turned to the run heading.
constexpr std::array<std::array<std::int64_t, 2>, session_detail::land_bombers_per_run> bomber_offsets{{{0, 0}, {-70, 70}, {-70, -70}}};

[[nodiscard]] math::Vec3 offset_by(Calc& c, const math::Vec3& point, const math::SinCos& heading, const std::size_t slot) {
    const auto x = Fixed::from_raw(bomber_offsets[slot][0] * Fixed::scale);
    const auto y = Fixed::from_raw(bomber_offsets[slot][1] * Fixed::scale);
    return {c.add(point.x, c.sub(c.mul(x, heading.cosine), c.mul(y, heading.sine))),
        c.add(point.y, c.add(c.mul(x, heading.sine), c.mul(y, heading.cosine))), point.z};
}

[[nodiscard]] math::Vec3 forward_of(Calc& c, const math::SinCos& heading, const Fixed pitch) {
    const auto climb = math::sin_cos_turn(c.turns(pitch));
    return {c.mul(heading.cosine, climb.cosine), c.mul(heading.sine, climb.cosine), climb.sine};
}

// LC-60: a bomber's pose: its run heading (turns) and its pitch (degrees, nose up), the facing forward_of gives.
[[nodiscard]] std::optional<math::Quat> bomber_rotation(Calc& c, const Fixed heading, const Fixed pitch) {
    const auto turned = yaw_rotation(c.degrees(heading));
    const auto half = math::sin_cos_turn(c.div(pitch, Fixed::from_raw(720 * Fixed::scale)));
    if (!c.ok || !turned) return std::nullopt;
    const auto rotation = math::compose(turned.value(),
        math::Quat{Fixed{}, Fixed::from_raw(-half.sine.raw()), Fixed{}, half.cosine});
    if (!rotation) return std::nullopt;
    return rotation.value();
}

[[nodiscard]] std::vector<LiveUnit>::iterator bomber_unit(std::vector<LiveUnit>& live, const EntityId id) {
    const auto found = std::lower_bound(live.begin(), live.end(), id,
        [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
    return found != live.end() && found->state.entity_id == id ? found : live.end();
}

// LC-60: one frame of a bomber along its straight path. Before its end gate it pitches towards its steering point by at most
// its lift (only a bomber that can turn does) and flies its speed along its facing, stopping at the gate; once past the gate
// it flies the rest of the frame on and leaves the battle. True when it left.
bool fly(Calc& c, const LandBombingRules::Bomber& bomber, const LandTerrain& terrain, const math::SinCos& heading,
    session_detail::LandBomber& unit) {
    auto& position = unit.position;
    auto distance = bomber.speed;
    const auto to_gate = c.add(c.mul(heading.cosine, c.sub(unit.end.x, position.x)), c.mul(heading.sine, c.sub(unit.end.y, position.y)));
    if (to_gate > Fixed::from_raw(Fixed::scale / 1000)) {
        auto dx = c.sub(unit.end.x, position.x), dy = c.sub(unit.end.y, position.y);
        const auto dz = c.sub(unit.end.z, position.z);
        const auto remaining = c.hypot(dx, dy, dz);
        if (const auto planar = c.hypot(dx, dy); planar > Fixed{}) { dx = c.div(dx, planar); dy = c.div(dy, planar); }
        const auto step_x = c.mul(dx, bomber.speed), step_y = c.mul(dy, bomber.speed);
        // LC-60: the steering point is a frame ahead, heading for the path end's height, and held at least Hover_Offset
        // above the ground there by a climb of half the speed.
        auto height = remaining > Fixed{} ? c.add(c.div(c.mul(bomber.speed, dz), remaining), position.z) : position.z;
        const auto climb = Fixed::from_raw(bomber.speed.raw() / 2);
        const auto ground = ground_at(terrain, c.add(position.x, step_x), c.add(position.y, step_y));
        const auto above = c.sub(position.z, ground);
        if (height < c.add(bomber.hover, ground)) {
            if (bomber.hover > above) height = c.add(std::min(climb, c.sub(bomber.hover, above)), position.z);
            else if (above < c.add(c.add(climb, climb), bomber.hover)) height = position.z;
        }
        if (bomber.turn > Fixed{}) {
            const auto turn = math::atan2_turn(c.sub(height, position.z), c.hypot(step_x, step_y));
            if (!turn) { c.ok = false; return false; }
            const auto wanted = c.degrees(turn.value());
            const auto change = c.sub(wanted, unit.pitch);
            if (change > bomber.lift) unit.pitch = c.add(unit.pitch, bomber.lift);
            else if (change < Fixed::from_raw(-bomber.lift.raw())) unit.pitch = c.sub(unit.pitch, bomber.lift);
            else unit.pitch = wanted;
        }
        if (bomber.speed == Fixed{}) return false;
        const auto forward = forward_of(c, heading, unit.pitch);
        const auto along = c.add(c.mul(heading.cosine, forward.x), c.mul(heading.sine, forward.y));
        if (along != Fixed{}) {
            auto step = c.div(to_gate, along);
            if (step.raw() < 0) step = Fixed::from_raw(-step.raw());
            const auto move = std::min(step, distance);
            position = {c.add(position.x, c.mul(forward.x, move)), c.add(position.y, c.mul(forward.y, move)),
                c.add(position.z, c.mul(forward.z, move))};
            if (!(step < distance)) return false;
            distance = c.sub(distance, step);
        }
    }
    const auto forward = forward_of(c, heading, unit.pitch);
    position = {c.add(position.x, c.mul(forward.x, distance)), c.add(position.y, c.mul(forward.y, distance)),
        c.add(position.z, c.mul(forward.z, distance))};
    return true;
}

// LC-61/64: commands and the HUD read the previous service's verdict, even if the held term has since changed.
bool strikes_enabled(const TacticalSetup& setup) {
    return !setup.match_policy || setup.match_policy->allow_superweapons;
}

bool strike_ready(const auto& record) {
    return record.available && !record.active;
}

// LC-63: use the same live-object and inclusive 3D radius test for a command and its targeting decal.
struct PreventionSource {
    PlayerId owner;
    TypeId type;
    math::Vec3 position;
};

bool strike_prevented(const LandBombingRules& rules, const PlayerId issuer, const LandStrikePayload& strike,
    const auto& units, const auto& source_of) {
    if (strike.kind != LandStrikeKind::bombing_run || rules.preventions.empty()) return false;
    return std::any_of(units.begin(), units.end(), [&](const auto& unit) {
        if (unit.durability && unit.durability->hull.raw() <= 0) return false;
        const auto source = source_of(unit);
        if (source.owner == issuer) return false;
        const auto radius = rules.prevention(source.type);
        if (radius.raw() <= 0) return false;
        Calc c;
        const auto dx = c.sub(source.position.x, strike.target.x);
        const auto dy = c.sub(source.position.y, strike.target.y);
        const auto dz = c.sub(source.position.z, strike.target.z);
        const auto distance = c.add(c.add(c.mul(dx, dx), c.mul(dy, dy)), c.mul(dz, dz));
        const auto reach = c.mul(radius, radius);
        return !c.ok || reach >= distance;
    });
}

} // namespace

bool LandBombingRules::prevents_strike(const TacticalSnapshot& snapshot, const PlayerId issuer,
    const LandStrikePayload& strike) const {
    return strike_prevented(*this, issuer, strike, snapshot.instances(), [](const TacticalInstance& unit) {
        const auto& rows = unit.fixed_transform.rows;
        return PreventionSource{unit.owner, unit.type_id, {rows[0][3], rows[1][3], rows[2][3]}};
    });
}

std::optional<std::size_t> TacticalSession::Impl::land_bombardment_index(const PlayerId player) const noexcept {
    const auto& records = land->bombardments;
    const auto found = std::lower_bound(records.begin(), records.end(), player,
        [](const session_detail::LandBombardment& record, const PlayerId key) { return record.player < key; });
    if (found == records.end() || found->player != player) return std::nullopt;
    return static_cast<std::size_t>(found - records.begin());
}

Event TacticalSession::Impl::land_strike_command(const std::vector<LiveUnit>& live, const PlayerCommand& command,
    const LandStrikePayload& strike, const std::uint64_t tick) {
    const auto issuer = command.key.player_id;
    Event event{tick, EventKind::order_rejected, issuer, command.key.sequence, invalid_entity_id, OrderKind::land_strike,
        RejectReason::ability_unavailable};
    if (strike.kind == LandStrikeKind::bombing_run) return land_bombing_command(event, strike, tick, live);
    if (strike.kind != LandStrikeKind::bombardment) return event;
    const auto* player = player_of(issuer);
    const auto index = land_bombardment_index(issuer);
    if (!player || !index) return event;
    // LC-65: a fogged or shielded point is refused before availability is read. A raised base shield whose radius exceeds
    // the 3D distance to the point shields it, whoever owns it.
    const auto seat = static_cast<std::size_t>(player - setup.players.data());
    if ((fog && !fog->revealed(seat, strike.target)) || land_base_shield_covers(live, strike.target)) {
        event.reason = RejectReason::invalid_position;
        return event;
    }
    // LC-64: the superweapons option, the previous service's verdict and no bombardment under way.
    auto& record = land->bombardments[*index];
    if (!strikes_enabled(setup) || !strike_ready(record)) return event;
    const auto& row = *land->content.bombardment.row(issuer);
    const auto& rules = land->content.bombardment;
    record.available = false;
    record.active = true;
    record.shot = 0;
    record.salvo = 0;
    record.next_shot_frame = tick + row.shot_frames + row.initial_frames;
    record.target = strike.target;
    CombatRandom random(setup.seed, tick, issuer, land_strike_slot);
    record.distribution_index = rules.distribution.empty() ? 0U
        : random.uniform(0, static_cast<std::uint32_t>(rules.distribution.size() - 1));
    event.kind = EventKind::order_accepted;
    event.reason = RejectReason::none;
    return event;
}

Event TacticalSession::Impl::land_bombing_command(Event event, const LandStrikePayload& strike, const std::uint64_t tick,
    const std::vector<LiveUnit>& live) {
    const auto issuer = event.player;
    const auto* player = player_of(issuer);
    const auto& rules = land->content.bombing;
    const auto* row = rules.row(issuer);
    if (!player || !row) return event;
    // LC-62/63: a fogged or shielded point, or one within the prevention radius of an object the caller does not own, is
    // refused before availability is read. The radius reaches its own edge.
    const auto seat = static_cast<std::size_t>(player - setup.players.data());
    const bool prevented = strike_prevented(rules, issuer, strike, live, [](const LiveUnit& unit) {
        return PreventionSource{unit.state.owner, unit.state.type_id, unit.state.position};
    });
    if ((fog && !fog->revealed(seat, strike.target)) || land_base_shield_covers(live, strike.target) || prevented) {
        event.reason = RejectReason::invalid_position;
        return event;
    }
    // LC-61: the superweapons option, the previous service's verdict and no run under way.
    auto& record = land->bombing_runs[static_cast<std::size_t>(row - rules.players.data())];
    if (!strikes_enabled(setup) || !strike_ready(record)) return event;
    // The three bombers take the next identities in the frame's strike service.
    if (next_id == invalid_entity_id || next_id >= script_creation_namespace - session_detail::land_bombers_per_run) return event;
    Calc c;
    const auto [start, end] = run_path(c, rules, land->occupancy.terrain(), strike.target);
    const auto heading = math::atan2_turn(c.sub(end.y, start.y), c.sub(end.x, start.x));
    if (!c.ok || !heading) return event;
    const auto turned = math::sin_cos_turn(heading.value());
    std::vector<session_detail::LandBomber> bombers;
    for (std::size_t slot = 0; slot < session_detail::land_bombers_per_run; ++slot)
        bombers.push_back({offset_by(c, start, turned, slot), offset_by(c, end, turned, slot),
            offset_by(c, strike.target, turned, slot)});
    if (!c.ok) return event;
    record.available = false;
    record.active = true;
    record.last_run_frame = tick;
    record.heading = heading.value();
    record.bombers = std::move(bombers);
    event.kind = EventKind::order_accepted;
    event.reason = RejectReason::none;
    return event;
}

// LC-61, LC-68: the allowed terms each held card adds for its owner, or with Apply_To_All_Allies for every ally of the
// owner. A card counts while an allied holder of it lives, as the held deploy card does (LR5-10).
bool TacticalSession::Impl::land_strike_allowed(const std::vector<LiveUnit>& live, const PlayerId player,
    const LandStrikeKind kind) const {
    for (const auto& account : ledgers) for (const auto& held : account.completed) {
        const auto* card = economy.upgrade(held.type);
        const bool bombing = kind == LandStrikeKind::bombing_run;
        if (!card || !(bombing ? card->bombing_term : card->bombard_term) || held.script_identity
            || ((bombing ? card->bombing_all_allies : card->bombard_all_allies) ? !allied(account.player, player)
                                                                                : account.player != player)) continue;
        const auto holder = std::lower_bound(live.begin(), live.end(), held.station,
            [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; });
        if (holder == live.end() || holder->state.entity_id != held.station
            || (holder->durability && holder->durability->hull.raw() <= 0)
            || !allied(account.player, holder->state.owner)) continue;
        return true;
    }
    return false;
}

std::vector<LandStrikeView> TacticalSession::Impl::land_strike_views(const std::vector<LiveUnit>& live) const {
    std::vector<LandStrikeView> views;
    if (!land || !strikes_enabled(setup)) return views;
    views.reserve(land->bombardments.size() + land->bombing_runs.size());
    const auto publish = [&](const auto& records, const LandStrikeKind kind) {
        for (const auto& record : records)
            views.push_back({record.player, kind, land_strike_allowed(live, record.player, kind), strike_ready(record)});
    };
    publish(land->bombardments, LandStrikeKind::bombardment);
    publish(land->bombing_runs, LandStrikeKind::bombing_run);
    return views;
}

core::Result<void> TacticalSession::Impl::land_bombing_service(std::vector<LiveUnit>& live,
    std::vector<Projectile>& spawned, std::vector<std::pair<PlayerId, LandStrikeKind>>& spent) {
    const auto tick = completed_tick;
    const auto& rules = land->content.bombing;
    const auto& terrain = land->occupancy.terrain();
    for (std::size_t index = 0; index < land->bombing_runs.size(); ++index) {
        auto& record = land->bombing_runs[index];
        const auto& bomber = rules.players[index].bomber;
        if (record.active) {
            Calc c;
            const auto heading = math::sin_cos_turn(record.heading);
            // LC-61: a bomber that left the battle (killed in this frame's combat) drops out with its marker.
            std::erase_if(record.bombers, [&](const session_detail::LandBomber& unit) {
                if (unit.object == invalid_entity_id || bomber_unit(live, unit.object) != live.end()) return false;
                land->bindings.erase(unit.object);
                return true;
            });
            // LC-60: the run's bombers are live objects of their player from its first frame, at their start poses.
            for (auto& unit : record.bombers) {
                if (unit.object != invalid_entity_id) continue;
                if (next_id == invalid_entity_id || next_id >= script_creation_namespace)
                    return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                        "land bombing run object identity exhausted"));
                const auto rotation = bomber_rotation(c, record.heading, unit.pitch);
                if (!rotation) return overflow("pose");
                auto object = new_unit(UnitState{next_id, bomber.type, record.player, unit.position, *rotation, {}}, tick);
                // The service flies and fires it; it has no movement or weapon state of its own.
                object.motion.reset(); object.combat.reset();
                unit.object = next_id++;
                land->bindings.emplace(unit.object, std::pair{bomber.type, record.player});
                live.insert(std::lower_bound(live.begin(), live.end(), unit.object,
                    [](const LiveUnit& row, const EntityId key) { return row.state.entity_id < key; }), std::move(object));
            }
            for (std::size_t slot = 0; slot < record.bombers.size();) {
                auto& unit = record.bombers[slot];
                if (fly(c, bomber, terrain, heading, unit)) {
                    // LC-61: a bomber that crosses its path's end leaves the battle with its marker, without dying.
                    if (const auto object = bomber_unit(live, unit.object); object != live.end()) live.erase(object);
                    land->bindings.erase(unit.object);
                    record.bombers.erase(record.bombers.begin() + static_cast<std::ptrdiff_t>(slot));
                    continue;
                }
                if (!c.ok) return overflow("flight");
                if (const auto object = bomber_unit(live, unit.object); object != live.end()) {
                    const auto rotation = bomber_rotation(c, record.heading, unit.pitch);
                    if (!rotation) return overflow("pose");
                    object->state.position = unit.position;
                    object->state.rotation = *rotation;
                    object->placement_cache.reset();
                    object->banked_placement_cache.reset();
                }
                // LC-60, LC-69: a bomber keeps its marker as its target until the marker is out of its range; within range its
                // weapon drops its bombs, released along its own facing.
                const auto in_range = c.hypot(c.sub(unit.marker.x, unit.position.x), c.sub(unit.marker.y, unit.position.y))
                    <= bomber.attack_range;
                if (!c.ok) return overflow("range");
                if (unit.state != session_detail::LandBomberState::leaving && in_range && bomber.shot && tick >= unit.next_fire) {
                    if (next_projectile == std::numeric_limits<std::uint64_t>::max())
                        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                            "land bombing run projectile identity exhausted"));
                    CombatEvent fired;
                    fired.tick = tick;
                    fired.shooter = invalid_entity_id;
                    fired.weapon = object_weapon;
                    fired.target = invalid_entity_id;
                    fired.origin = unit.position;
                    fired.aim = unit.marker;
                    fired.launch = forward_of(c, heading, unit.pitch);
                    if (!c.ok) return overflow("bomb launch");
                    auto projectile = detail::launch_projectile(fired, *bomber.shot, record.player, false, next_projectile, {});
                    if (!projectile) return core::Result<void>::failure(projectile.error());
                    ++next_projectile;
                    spawned.push_back(std::move(projectile).value());
                    if (++unit.pulse < bomber.pulses) unit.next_fire = tick + bomber.pulse_frames;
                    else { unit.pulse = 0; unit.next_fire = tick + bomber.recharge_frames; }
                }
                if (unit.state == session_detail::LandBomberState::approaching && in_range)
                    unit.state = session_detail::LandBomberState::attacking;
                else if (unit.state == session_detail::LandBomberState::attacking && !in_range)
                    unit.state = session_detail::LandBomberState::leaving;
                ++slot;
            }
            if (!c.ok) return overflow("flight");
            // LC-61: the last bomber gone ends the run; the recharge starts and the player's bombing run cards are used up.
            if (record.bombers.empty()) {
                record.active = false;
                record.available_frame = tick + rules.recharge_frames;
                spent.emplace_back(record.player, LandStrikeKind::bombing_run);
            }
        }
        // LC-61: a network game needs no recharge; any other battle waits for the recharge frame.
        if (!record.active)
            record.available = land_strike_allowed(live, record.player, LandStrikeKind::bombing_run)
                && (setup.departure_policy || record.available_frame <= tick);
    }
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::Impl::land_strike_service(std::vector<LiveUnit>& live,
    std::vector<Projectile>& spawned, std::vector<std::pair<PlayerId, LandStrikeKind>>& spent) {
    const auto tick = completed_tick;
    const auto& rules = land->content.bombardment;
    if (auto bombed = land_bombing_service(live, spawned, spent); !bombed) return bombed;
    const auto allowed = [&](const PlayerId player) { return land_strike_allowed(live, player, LandStrikeKind::bombardment); };
    for (std::size_t index = 0; index < land->bombardments.size(); ++index) {
        auto& record = land->bombardments[index];
        const auto& row = rules.players[index];
        if (row.shots.empty()) continue;
        if (!record.active) {
            // LC-68: a network game needs no recharge; any other battle waits for the recharge frame.
            record.available = allowed(record.player) && (setup.departure_policy || record.available_frame <= tick);
            continue;
        }
        if (tick <= record.next_shot_frame) continue;
        const auto& shot = row.shots[std::min<std::size_t>(record.salvo, row.shots.size() - 1)];
        auto point = record.target;
        // LC-67: every shot of a salvo after the very first lands in the next authored quarter at a drawn angle and range.
        if (row.shots_per_salvo > 1 && (record.shot != 0 || record.salvo != 0) && !rules.distribution.empty()) {
            const auto slot = record.distribution_index < rules.distribution.size() ? record.distribution_index : 0U;
            record.distribution_index = slot + 1;
            const auto quarter = ((rules.distribution[slot] % 4) + 4) % 4;
            CombatRandom random(setup.seed, tick, record.player, land_strike_slot);
            const auto degrees = spread(random, Fixed::from_raw(std::int64_t{quarter} * 90 * Fixed::scale),
                Fixed::from_raw((std::int64_t{quarter} * 90 + 89) * Fixed::scale));
            const auto radius = spread(random, std::max(Fixed{}, shot.blast_range), row.blob_size);
            const auto turn = math::divide(degrees, Fixed::from_raw(360 * Fixed::scale));
            if (!turn) return core::Result<void>::failure(turn.error());
            const auto direction = math::sin_cos_turn(turn.value());
            const auto dx = math::multiply(direction.cosine, radius);
            const auto dy = math::multiply(direction.sine, radius);
            if (!dx || !dy) return core::Result<void>::failure(!dx ? dx.error() : dy.error());
            const auto x = math::add(point.x, dx.value());
            const auto y = math::add(point.y, dy.value());
            if (!x || !y) return core::Result<void>::failure(!x ? x.error() : y.error());
            point.x = x.value();
            point.y = y.value();
        }
        const auto ox = math::add(point.x, rules.offset.x);
        const auto oy = math::add(point.y, rules.offset.y);
        const auto oz = math::add(point.z, rules.offset.z);
        if (!ox || !oy || !oz) return core::Result<void>::failure(!ox ? ox.error() : !oy ? oy.error() : oz.error());
        if (next_projectile == std::numeric_limits<std::uint64_t>::max())
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                "land bombardment projectile identity exhausted"));
        CombatEvent fired;
        fired.tick = tick;
        fired.shooter = invalid_entity_id;
        fired.weapon = object_weapon;
        fired.target = invalid_entity_id;
        fired.origin = {ox.value(), oy.value(), oz.value()};
        fired.aim = point;
        auto projectile = detail::launch_projectile(fired, shot.profile, record.player, false, next_projectile, {});
        if (!projectile) return core::Result<void>::failure(projectile.error());
        ++next_projectile;
        spawned.push_back(std::move(projectile).value());
        ++record.shot;
        if (record.shot < row.shots_per_salvo) {
            record.next_shot_frame += row.shot_frames;
            continue;
        }
        ++record.salvo;
        if (record.salvo < row.salvos) {
            record.shot = 0;
            record.next_shot_frame += row.salvo_frames;
            continue;
        }
        // LC-68: the recharge starts at the last shot and the player's bombardment cards are used up.
        record.available_frame = tick + rules.recharge_frames;
        record.active = false;
        spent.emplace_back(record.player, LandStrikeKind::bombardment);
    }
    return core::Result<void>::success();
}

void TacticalSession::Impl::land_strike_spend(const std::vector<std::pair<PlayerId, LandStrikeKind>>& spent) {
    for (const auto& [player, kind] : spent) {
        auto* account = ledger_of(ledgers, player);
        if (!account) continue;
        std::vector<CompletedBuild> removed;
        std::erase_if(account->completed, [&](const CompletedBuild& held) {
            const auto* card = economy.upgrade(held.type);
            if (!card || !(kind == LandStrikeKind::bombing_run ? card->consume_after_bombing : card->consume_after_bombard))
                return false;
            removed.push_back(held);
            return true;
        });
        for (const auto& held : removed) retire_income_modifier(*account, held);
    }
}

void TacticalSession::Impl::initialize_land_strikes() {
    const auto& rules = land->content.bombardment;
    land->bombardments.clear();
    for (const auto& row : rules.players) {
        session_detail::LandBombardment record;
        record.player = row.player;
        record.available_frame = completed_tick + rules.recharge_frames;
        land->bombardments.push_back(record);
    }
    // LC-58/59: each player with a bomber may call a run once the full interval has passed.
    const auto& bombing = land->content.bombing;
    land->bombing_runs.clear();
    for (const auto& row : bombing.players) {
        session_detail::LandBombingRun record;
        record.player = row.player;
        record.available_frame = completed_tick + bombing.recharge_frames;
        land->bombing_runs.push_back(record);
    }
}

std::vector<TacticalSession::LandBombingView> TacticalSession::land_bombing_runs() const {
    std::vector<LandBombingView> result;
    if (!impl_->land) return result;
    for (const auto& record : impl_->land->bombing_runs) {
        LandBombingView view;
        view.player = record.player; view.available = record.available; view.active = record.active;
        view.available_frame = record.available_frame; view.last_run_frame = record.last_run_frame;
        view.heading = record.heading;
        for (const auto& bomber : record.bombers)
            view.bombers.push_back({bomber.position, bomber.end, bomber.marker, bomber.pitch,
                static_cast<std::uint8_t>(bomber.state), bomber.object});
        result.push_back(std::move(view));
    }
    return result;
}

} // namespace eawr::sim::tactical
