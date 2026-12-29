#include "session_impl.hpp"
#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"
#include "tactical_internal.hpp"
#include "eawr/sim/tactical/land_placement.hpp"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

// The land jet-pack flight (WLAB-16, #7084; docs/behaviour/walks/land-abilities.md). The ability part (the point rule, the
// recharge, the pending request) is the land ability effect of #3239; this file is its consumer. A jump is the squad's, not one
// member's: the order reaches every member, and the squad lifts off when each of its live members waits for it.
//
//   phase 1  the request waits the type's take-off wait, standing where it is (the squad is stopped);
//   lift-off the squad's movement body is moved at once to the landing point (the point, or the nearest legal position when
//            the ground there is not open: the original lands on the nearest walkable ground), keeping its formation offsets;
//   phase 2  each member flies level toward its body's landing position: the planar speed rises at the member's own walking
//            acceleration to the cruise speed (Alternate_Max_Speed), the height follows the ground at Hover_Offset and moves at
//            the lift rate (Max_Lift); nothing on the ground stops it;
//            within seven frames of its end the landing place is looked at once more: on closed ground or on another body the
//            squad goes for a new one, 50 units or more away. Until then its movement body meets nobody (land_airborne_squads);
//   phase 3  at the landing position the planar motion stops and the height comes down at the lift rate; then the member is an
//            ordinary walker again on its primary locomotor.
// The service runs after the land publication and before combat (session_land.cpp): the flying pose it writes is the one combat and
// fog read this tick. Serial, ascending unit id, fixed point only.
namespace eawr::sim::tactical {
namespace session_detail {

namespace {

[[nodiscard]] const LandSessionContent::Jump* jump_row(const LandSession& land, const TypeId type) {
    const auto& rows = land.content.jumps;
    const auto found = std::lower_bound(rows.begin(), rows.end(), type,
        [](const LandSessionContent::Jump& row, const TypeId key) { return row.type < key; });
    return found != rows.end() && found->type == type ? &*found : nullptr;
}

[[nodiscard]] const LandSessionContent::Jump* jump_row_of(const LandSession& land, const EntityId unit) {
    const auto bound = land.bindings.find(unit);
    return bound != land.bindings.end() ? jump_row(land, bound->second.first) : nullptr;
}

// The motion record of a member goes back to walking: no jump, the primary locomotor.
void end_jump(LandSession& land, const EntityId unit) {
    const auto found = land.ability_motion.find(unit);
    if (found == land.ability_motion.end()) return;
    auto& record = found->second;
    record.jump_phase = 0; record.jump_frames = 0; record.jump_speed = math::Fixed{};
    record.jump_point = math::Vec3{}; record.jump_position = math::Vec3{};
    record.locomotor = 0;
    if (record.idle()) land.ability_motion.erase(found);
}

// The squad stops where it stands: it leaves any formation or search and takes the stop order (as DEPLOY does).
void stop_jumping_squad(LandSession& land, std::vector<LiveUnit>& live, const EntityId squad_id, const std::size_t index,
    const std::uint64_t tick) {
    release_land_formation_member(land, squad_id);
    land.searches.erase(squad_id);
    static_cast<void>(land.movement.drop_order(index));
    static_cast<void>(land.movement.set_formation(index, 0, {}));
    auto* squad = land_live_unit(live, squad_id);
    if (squad == nullptr) return;
    squad->state.order = Order{};
    squad->state.order.issued_tick = tick;
    squad->state.order.kind = OrderKind::stop;
    for (const auto& member : land.movement.members()) {
        if (member.squad != index) continue;
        if (auto* child = land_live_unit(live, member.object)) child->state.order = squad->state.order;
    }
}

[[nodiscard]] const LandMovingMember* flight_member(const LandSession& land, const EntityId id) {
    const auto members = land.movement.members();
    const auto member = std::lower_bound(members.begin(), members.end(), id,
        [](const LandMovingMember& entry, const EntityId key) { return entry.object < key; });
    return member != members.end() && member->object == id ? &*member : nullptr;
}

struct FlightRates {
    math::Fixed cruise, step_up;
    std::optional<math::Fixed> increment; // absent for instant cruise
};

[[nodiscard]] std::optional<FlightRates> flight_rates(const LandLocomotionProfile& profile,
    const LandSessionContent::Jump& row, const math::Fixed dt) {
    // LSL-13: same land_physical_limit as skirmish/land_content.hpp. Only the final rates are
    // physical. Keep the original checked arithmetic for unsupported profiles.
    const auto speed = profile.maximum_speed;
    const bool supported = speed > math::Fixed{} && profile.acceleration >= math::Fixed{}
        && row.cruise_ratio > math::Fixed{} && row.lift_ratio >= math::Fixed{} && row.hover >= math::Fixed{};
    const auto flight_rate = [&](const math::Fixed ratio, math::Fixed& rate) {
        constexpr auto land_physical_limit = math::Fixed::from_raw(math::Fixed::scale << 24);
        const bool fits = math::try_multiply(speed, ratio, rate);
        if (!supported) return fits;
        if (!fits || rate > land_physical_limit) rate = land_physical_limit;
        return true;
    };
    FlightRates rates;
    math::Fixed lift, increment;
    if (!flight_rate(row.cruise_ratio, rates.cruise) || !flight_rate(row.lift_ratio, lift)
        || !math::try_multiply(lift, dt, rates.step_up)) return std::nullopt;
    if (profile.acceleration > math::Fixed{} && math::try_multiply(profile.acceleration, dt, increment))
        rates.increment = increment;
    return rates;
}

[[nodiscard]] bool flight_leg(const math::Vec3 start, const math::Vec2 end, math::Fixed& dx, math::Fixed& dy,
    math::Fixed& distance) {
    return math::try_subtract(end.x, start.x, dx) && math::try_subtract(end.y, start.y, dy)
        && math::try_length(math::Vec2{dx, dy}, distance);
}

// From rest a positive increment can build up through stationary frames. Only a zero increment or a
// zero step even at cruise rules out planar travel. With no lift only the final ground height matters.
[[nodiscard]] bool flight_stalls(const LandSession& land, const LandMovingMember& member, const math::Vec3 start,
    const math::Vec2 shift, const math::Fixed dt) {
    const auto* row = jump_row_of(land, member.object);
    if (row == nullptr) return false;
    const auto rates = flight_rates(member.profile, *row, dt);
    if (!rates) return false;
    math::Fixed advance;
    const bool stationary = rates->increment == math::Fixed{}
        || (math::try_multiply(rates->cruise, dt, advance) && advance == math::Fixed{});
    if (!stationary && rates->step_up != math::Fixed{}) return false;
    // Mirror restore_squad's translation. Failed arithmetic is not evidence of a zero step.
    math::Vec2 end;
    math::Fixed dx, dy, distance;
    if (!math::try_add(member.position.x, shift.x, end.x) || !math::try_add(member.position.y, shift.y, end.y)
        || !flight_leg(start, end, dx, dy, distance)) return false;
    if (stationary && distance > math::Fixed{}) return true;
    return rates->step_up == math::Fixed{} && start.z != land.occupancy.terrain().height_at(end.x, end.y).value_or(math::Fixed{});
}

// Puts the squad's movement body at another place on the ground, stopped. False: it stands where it stood.
[[nodiscard]] bool relocate_body(LandSession& land, LiveUnit& root, LandPathRequest& request, const math::Vec2 from, const math::Vec2 to) {
    const auto squad_id = root.state.entity_id;
    auto detached = land.movement.detach_squad(squad_id);
    if (!detached) return false;
    auto spare = *detached;
    if (!land.movement.restore_squad(std::move(*detached), to)) {
        // The squad must not vanish: it goes back where it stood.
        static_cast<void>(land.movement.restore_squad(std::move(spare), from));
        return false;
    }
    request.start = to;
    // Land publication ran before the jump service. Only the members fly, so the root already stands at the landing site.
    root.state.position = {to.x, to.y, land.occupancy.terrain().height_at(to.x, to.y).value_or(math::Fixed{})};
    return true;
}

// Moves the squad's movement body to the landing position and starts the flight of its members. False: nothing was started and
// the squad stands as it did (the caller drops the request).
[[nodiscard]] bool begin_flight(LandSession& land, std::vector<LiveUnit>& live, const EntityId squad_id, const std::uint64_t tick,
    const math::Fixed dt, const std::vector<EntityId>& ids) {
    const auto squads = land.movement.squads();
    const auto at = std::find_if(squads.begin(), squads.end(), [&](const LandMovingSquad& row) { return row.object == squad_id; });
    const auto request = land.requests.find(squad_id);
    auto* root = land_live_unit(live, squad_id);
    if (at == squads.end() || request == land.requests.end() || root == nullptr) return false;
    const auto index = static_cast<std::size_t>(at - squads.begin());
    const auto from = at->position;
    if (ids.empty()) return false;
    const auto lead = land.ability_motion.find(ids.front());
    if (lead == land.ability_motion.end()) return false;
    const auto point = lead->second.jump_point;
    LandPlacementQuery query;
    query.mask = request->second.mask; query.from = from; query.desired = {point.x, point.y};
    query.radius = land.movement.hard_radius(index).value_or(request->second.radius);
    query.facing = at->facing;
    const auto placement = land_find_open_position(land.occupancy, query);
    if (placement.status == LandPlacementStatus::none) return false;
    math::Vec2 shift;
    const bool translated = math::try_subtract(placement.position.x, from.x, shift.x)
        && math::try_subtract(placement.position.y, from.y, shift.y);
    std::vector<math::Vec3> starts;
    for (const auto id : ids) {
        const auto* unit = land_live_unit(live, id);
        const auto* member = flight_member(land, id);
        if (unit == nullptr || member == nullptr) return false;
        if (translated && flight_stalls(land, *member, unit->state.position, shift, dt)) return false;
        starts.push_back(unit->state.position);
    }
    stop_jumping_squad(land, live, squad_id, index, tick);
    if (!relocate_body(land, *root, request->second, from, placement.position)) return false;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        auto& record = land.ability_motion[ids[i]];
        record.jump_phase = 2; record.jump_frames = 0; record.jump_speed = math::Fixed{};
        record.jump_point = math::Vec3{}; record.jump_position = starts[i];
    }
    return true;
}

// The original looks at the landing place when at most seven frames of flight are left.
constexpr std::int64_t landing_check_frames = 7;
// A new landing place lies at least this far from the old one.
constexpr auto landing_search_start = math::Fixed::from_raw(50 * math::Fixed::scale);

// Squads that stay out of the landing test of `squad_id`: those in the air, and those that board it or that it boards.
[[nodiscard]] std::vector<EntityId> landing_ignores(const LandSession& land, const EntityId squad_id) {
    auto ignored = land_airborne_squads(land);
    const auto squad_of = [&](const EntityId id) {
        const auto* member = flight_member(land, id);
        return member != nullptr ? land.movement.squads()[member->squad].object : id;
    };
    for (const auto& [entrant, entry] : land.garrison_entries) {
        if (entry.phase != LandGarrisonPhase::moving && entry.phase != LandGarrisonPhase::fading) continue;
        const auto host = squad_of(entry.host);
        if (host == squad_id) ignored.push_back(entrant);
        else if (entrant == squad_id) ignored.push_back(host);
    }
    return ignored;
}

// WLAB-16: just before the landing, a squad whose place is closed ground or holds another body goes for a new one: the first open
// cell on rings from 50 units around the old place, from the squad's facing. Other bodies do not count in that search, so the next
// visit can move it again. Once the place is clear the landing has begun and nobody looks again: a body that walks in after that
// does not send the squad away.
void adjust_landings(LandSession& land, std::vector<LiveUnit>& live, const math::Fixed dt) {
    auto arriving = land_airborne_squads(land);
    std::sort(arriving.begin(), arriving.end());
    const auto frames = math::Fixed::from_raw(landing_check_frames * math::Fixed::scale);
    for (const auto squad_id : arriving) {
        const auto squads = land.movement.squads();
        const auto at = std::find_if(squads.begin(), squads.end(), [&](const LandMovingSquad& row) { return row.object == squad_id; });
        const auto request = land.requests.find(squad_id);
        auto* root = land_live_unit(live, squad_id);
        if (at == squads.end() || request == land.requests.end() || root == nullptr) continue;
        const auto index = static_cast<std::size_t>(at - squads.begin());
        std::vector<EntityId> ids;
        bool close = false, accepted = false;
        for (const auto& member : land.movement.members()) {
            if (member.squad != index) continue;
            ids.push_back(member.object);
            accepted = accepted || land.ability_motion.at(member.object).jump_frames != 0;
            const auto* row = jump_row_of(land, member.object);
            const auto rates = row != nullptr ? flight_rates(member.profile, *row, dt) : std::nullopt;
            math::Fixed dx, dy, distance, advance, reach;
            close = close || (rates && flight_leg(land.ability_motion.at(member.object).jump_position, member.position, dx, dy, distance)
                && math::try_multiply(rates->cruise, dt, advance) && math::try_multiply(advance, frames, reach) && distance <= reach);
        }
        if (accepted || !close) continue;
        LandPlacementQuery query;
        query.mask = request->second.mask; query.from = query.desired = at->position;
        query.radius = land.movement.hard_radius(index).value_or(request->second.radius);
        query.facing = at->facing;
        const auto from = at->position;
        if (land_find_open_position(land.occupancy, query).status == LandPlacementStatus::exact
            && !land.movement.body_overlapped(index, landing_ignores(land, squad_id))) {
            for (const auto id : ids) land.ability_motion.at(id).jump_frames = 1;
            continue;
        }
        query.start_radius = landing_search_start;
        const auto placement = land_find_open_position(land.occupancy, query);
        math::Vec2 shift;
        if (placement.status == LandPlacementStatus::none || !math::try_subtract(placement.position.x, from.x, shift.x)
            || !math::try_subtract(placement.position.y, from.y, shift.y)
            || std::any_of(ids.begin(), ids.end(), [&](const EntityId id) {
                const auto* member = flight_member(land, id);
                return member == nullptr || flight_stalls(land, *member, land.ability_motion.at(id).jump_position, shift, dt);
            })) continue;
        static_cast<void>(relocate_body(land, *root, request->second, from, placement.position));
    }
}

// `value` moves toward `target` by at most `step`.
[[nodiscard]] math::Fixed approach_height(const math::Fixed value, const math::Fixed target, const math::Fixed step) {
    math::Fixed moved;
    if (value < target) return math::try_add(value, step, moved) && moved < target ? moved : target;
    return math::try_subtract(value, step, moved) && target < moved ? moved : target;
}

} // namespace

// Whether a member of the squad is jumping: it has a flight row and is waiting for the lift-off, flying or coming down.
bool land_squad_jumping(const LandSession& land, const std::size_t squad) {
    if (land.ability_motion.empty()) return false;
    for (const auto& member : land.movement.members()) {
        if (member.squad != squad) continue;
        const auto found = land.ability_motion.find(member.object);
        if (found == land.ability_motion.end() || found->second.jump_phase == 0) continue;
        if (found->second.jump_phase >= 2 || jump_row_of(land, member.object) != nullptr) return true;
    }
    return false;
}

std::vector<EntityId> land_airborne_squads(const LandSession& land) {
    std::vector<EntityId> airborne;
    if (land.ability_motion.empty()) return airborne;
    const auto squads = land.movement.squads();
    std::vector<std::size_t> flying(squads.size()), total(squads.size());
    for (const auto& member : land.movement.members()) {
        ++total[member.squad];
        const auto found = land.ability_motion.find(member.object);
        if (found != land.ability_motion.end() && found->second.jump_phase == 2) ++flying[member.squad];
    }
    for (std::size_t i = 0; i < squads.size(); ++i)
        if (total[i] != 0 && flying[i] == total[i]) airborne.push_back(squads[i].object);
    return airborne;
}

} // namespace session_detail

void TacticalSession::Impl::land_jump_service(std::vector<LiveUnit>& live) {
    using namespace session_detail;
    auto& state = *land;
    auto& records = state.ability_motion;
    if (records.empty() || state.content.jumps.empty()) return;
    const auto tick = completed_tick;
    // A unit that died while flying leaves its record.
    for (auto record = records.begin(); record != records.end();) {
        if (record->second.jump_phase >= 2 && land_live_unit(live, record->first) == nullptr) record = records.erase(record);
        else ++record;
    }
    // Phase 1: count the wait; a squad whose live members all wait the whole time lifts off, a squad with a member that does not
    // wait drops the request (a part of a squad cannot lift off).
    for (auto& [id, record] : records) {
        // A casualty keeps its saved wait. A dead reinforcement's type binding can be absent after restore.
        if (record.jump_phase == 1 && land_live_unit(live, id) != nullptr && jump_row_of(state, id) != nullptr)
            ++record.jump_frames;
    }
    std::vector<EntityId> lifting, dropped;
    {
        const auto squads = state.movement.squads();
        const auto members = state.movement.members();
        for (std::size_t index = 0; index < squads.size(); ++index) {
            std::size_t total = 0, waiting = 0, ready = 0;
            std::vector<EntityId> pending;
            math::Vec2 destination{};
            bool split = false;
            for (const auto& member : members) {
                if (member.squad != index) continue;
                ++total;
                const auto found = records.find(member.object);
                const auto* row = jump_row_of(state, member.object);
                if (found == records.end() || found->second.jump_phase != 1 || row == nullptr) continue;
                // A retarget can reach only some members. The shared body needs one landing XY.
                const auto& point = found->second.jump_point;
                const math::Vec2 xy{point.x, point.y};
                if (waiting == 0) destination = xy;
                else if (xy != destination) split = true;
                ++waiting; pending.push_back(member.object);
                if (found->second.jump_frames >= row->takeoff_frames) ++ready;
            }
            if (waiting == 0) continue;
            if (waiting != total || split) dropped.insert(dropped.end(), pending.begin(), pending.end());
            else if (ready == total) lifting.push_back(squads[index].object);
        }
    }
    for (const auto id : dropped) end_jump(state, id);
    const auto dt = math::Fixed::from_ratio(1, logical_frames_per_second).value();
    std::sort(lifting.begin(), lifting.end());
    for (const auto squad_id : lifting) {
        std::vector<EntityId> ids;
        {
            const auto squads = state.movement.squads();
            const auto at = std::find_if(squads.begin(), squads.end(), [&](const LandMovingSquad& row) { return row.object == squad_id; });
            if (at == squads.end()) continue;
            const auto index = static_cast<std::size_t>(at - squads.begin());
            for (const auto& member : state.movement.members()) if (member.squad == index) ids.push_back(member.object);
        }
        std::sort(ids.begin(), ids.end());
        if (!begin_flight(state, live, squad_id, tick, dt, ids)) for (const auto id : ids) end_jump(state, id);
    }
    adjust_landings(state, live, dt);
    // Phases 2 and 3: every flying member, ascending id.
    const auto& terrain = state.occupancy.terrain();
    std::vector<EntityId> landed;
    for (auto& [id, record] : records) {
        if (record.jump_phase < 2) continue;
        auto* unit = land_live_unit(live, id);
        const auto* row = jump_row_of(state, id);
        const auto* member = flight_member(state, id);
        if (unit == nullptr || row == nullptr || member == nullptr) { landed.push_back(id); continue; }
        const auto rates = flight_rates(member->profile, *row, dt);
        if (!rates) { landed.push_back(id); continue; }
        auto position = record.jump_position;
        const auto ground = [&](const math::Fixed x, const math::Fixed y) { return terrain.height_at(x, y).value_or(math::Fixed{}); };
        if (record.jump_phase == 2) {
            math::Fixed dx, dy, distance, advance, hover_height, accelerated;
            if (!flight_leg(position, member->position, dx, dy, distance)) { landed.push_back(id); continue; }
            // The planar speed rises at the member's own acceleration (a member with none flies at the cruise speed at once).
            if (rates->increment && math::try_add(record.jump_speed, *rates->increment, accelerated))
                record.jump_speed = std::min(rates->cruise, accelerated);
            else record.jump_speed = rates->cruise;
            if (!math::try_multiply(record.jump_speed, dt, advance)) { landed.push_back(id); continue; }
            if (!(advance < distance)) {
                position.x = member->position.x; position.y = member->position.y;
                record.jump_speed = math::Fixed{};
                record.jump_phase = 3; record.jump_frames = 0;
            } else {
                math::Fixed ux, uy, mx, my;
                if (!math::try_divide(dx, distance, ux) || !math::try_divide(dy, distance, uy)
                    || !math::try_multiply(ux, advance, mx) || !math::try_multiply(uy, advance, my)
                    || !math::try_add(position.x, mx, position.x) || !math::try_add(position.y, my, position.y)) { landed.push_back(id); continue; }
            }
            if (!math::try_add(ground(position.x, position.y), row->hover, hover_height)) { landed.push_back(id); continue; }
            position.z = approach_height(position.z, record.jump_phase == 3 ? ground(position.x, position.y) : hover_height, rates->step_up);
        } else {
            position.z = approach_height(position.z, ground(position.x, position.y), rates->step_up);
        }
        record.jump_position = position;
        unit->state.position = position;
        if (record.jump_phase == 3 && position.z == ground(position.x, position.y)) landed.push_back(id);
    }
    for (const auto id : landed) end_jump(state, id);
}

} // namespace eawr::sim::tactical
