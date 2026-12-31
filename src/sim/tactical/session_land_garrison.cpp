#include "session_land_garrison.hpp"
#include "session_impl.hpp"
#include "session_land_control.hpp"
#include "session_land_formation.hpp"
#include "session_tick.hpp"
#include "tactical_internal.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>
#include <utility>

namespace eawr::sim::tactical::session_detail {
namespace {
using math::Fixed;
using math::Vec2;

// The host's pose in the plane: position, heading in turns and the forward unit vector (cosine, sine).
struct Pose {
    Vec2 position;
    Fixed turns;
    math::SinCos direction;
};

std::optional<Pose> state_pose(const UnitState& state) {
    const auto yaw = yaw_degrees(state.rotation);
    if (!yaw) return std::nullopt;
    const auto turns = math::divide(yaw.value(), Fixed::from_raw(360 * Fixed::scale));
    if (!turns) return std::nullopt;
    return Pose{{state.position.x, state.position.y}, turns.value(), math::sin_cos_turn(turns.value())};
}

Pose saved_pose(const LandGarrisonEntry& entry) {
    return Pose{entry.host_position, entry.host_facing, math::sin_cos_turn(entry.host_facing)};
}

bool offset_point(const Vec2 from, const Vec2 direction, const Fixed distance, Vec2& result) {
    Fixed dx, dy;
    return math::try_multiply(direction.x, distance, dx) && math::try_multiply(direction.y, distance, dy)
        && math::try_add(from.x, dx, result.x) && math::try_add(from.y, dy, result.y);
}

// LG-BONE: a bone point is the model-space rest pose scaled, turned a quarter turn into the plane and rotated by the host
// heading; the animated skeleton is not consulted.
std::optional<Vec2> bone_point(const units::LandGarrisonData& data, const Pose& pose, const std::uint32_t index) {
    if (index >= data.bones.size() || !data.bones[index].position) return std::nullopt;
    const auto& model = *data.bones[index].position;
    Fixed scaled_x, scaled_y, first, second, east, north, world_x, world_y;
    if (!math::try_multiply(model.x, data.scale, scaled_x) || !math::try_multiply(model.y, data.scale, scaled_y))
        return std::nullopt;
    const Fixed turned_x = Fixed::from_raw(-scaled_y.raw()), turned_y = scaled_x;
    if (!math::try_multiply(turned_x, pose.direction.cosine, first) || !math::try_multiply(turned_y, pose.direction.sine, second)
        || !math::try_subtract(first, second, east) || !math::try_add(pose.position.x, east, world_x)
        || !math::try_multiply(turned_x, pose.direction.sine, first) || !math::try_multiply(turned_y, pose.direction.cosine, second)
        || !math::try_add(first, second, north) || !math::try_add(pose.position.y, north, world_y)) return std::nullopt;
    return Vec2{world_x, world_y};
}

// The unit vector from `from` to `to`, or nullopt when they coincide or the arithmetic overflows.
std::optional<Vec2> unit_toward(const Vec2 from, const Vec2 to) {
    Vec2 delta, direction;
    Fixed length;
    if (!math::try_subtract(to.x, from.x, delta.x) || !math::try_subtract(to.y, from.y, delta.y)
        || !math::try_length(delta, length) || length <= Fixed{}) return std::nullopt;
    if (!math::try_divide(delta.x, length, direction.x) || !math::try_divide(delta.y, length, direction.y)) return std::nullopt;
    return direction;
}

// G-04: the entrance point is the chosen host bone in the world, pushed out from the host centre by the entrance distance
// when it is positive; a host without that bone is entered at its centre.
std::optional<Vec2> entrance_point(const units::LandGarrisonData& data, const Pose& pose, const std::uint32_t bone) {
    const auto point = bone_point(data, pose, bone);
    if (!point) return pose.position;
    if (data.enter_distance <= Fixed{}) return point;
    const auto outward = unit_toward(pose.position, *point);
    if (!outward) return point;
    Vec2 pushed;
    if (!offset_point(*point, *outward, data.enter_distance, pushed)) return std::nullopt;
    return pushed;
}

// G-07: the exit starts at the host centre or at the occupant's own bone and runs along the host heading (or from the centre
// to that bone) by the exit distance, the host extent length when none is authored.
struct ExitPlan {
    Vec2 start, destination;
};
std::optional<ExitPlan> exit_plan(const units::LandGarrisonData& data, const Pose& pose, const std::uint32_t bone,
    const Fixed extent) {
    Vec2 start = pose.position;
    Vec2 direction{pose.direction.cosine, pose.direction.sine};
    if (const auto point = bone_point(data, pose, bone)) {
        start = *point;
        if (const auto outward = unit_toward(pose.position, *point)) direction = *outward;
    }
    const Fixed distance = data.exit_distance > Fixed{} ? data.exit_distance : extent;
    ExitPlan plan;
    plan.start = start;
    if (!offset_point(start, direction, distance, plan.destination)) return std::nullopt;
    return plan;
}

Fixed host_extent(const CombatTable& table, const TypeId type) {
    const auto* footprint = table.footprint(type);
    Fixed length;
    if (footprint == nullptr || !math::try_length({footprint->x_extent, footprint->y_extent}, length)) return Fixed{};
    return length;
}

const LandMovingMember* find_member(const LandSession& land, const EntityId object) {
    const auto members = land.movement.members();
    const auto found = std::lower_bound(members.begin(), members.end(), object,
        [](const LandMovingMember& row, const EntityId id) { return row.object < id; });
    return found != members.end() && found->object == object ? &*found : nullptr;
}

bool host_stationary(const LandSession& land, const LandGarrisonEntry& entry, const Pose& pose) {
    const auto stationary = [&](const LandMovingMember& member) {
        // LR13-26: nobody gets out while the host rises or comes down. One that was sent on and stopped again stays up, and
        // its waiting occupants leave from there.
        const auto index = static_cast<std::size_t>(&member - land.movement.members().data());
        if (member.hover > Fixed{} && index < land.hover_holds.size() && land.hover_holds[index]) return false;
        // LC-41: the movement body is stopped at the landing spot throughout flight and descent.
        const auto motion = land.ability_motion.find(member.object);
        if (motion != land.ability_motion.end() && motion->second.jump_phase >= 2) return false;
        if (member.state == LandWalkState::stopped || member.state == LandWalkState::deployed) return true;
        // G-07: Walk_Transition can wait for stop animation gates after braking ends.
        return member.profile.walk_transition && member.state == LandWalkState::stopping && member.speed == Fixed{}
            && pose.position == entry.host_position && pose.turns == entry.host_facing;
    };
    if (const auto* member = find_member(land, entry.host)) return stationary(*member);
    if (land.static_roots.contains(entry.host)) return true;
    // A company can declare the host on the team itself. Its pose is published by the
    // squad, but the locomotor and jump states belong to the bodies in that squad.
    const auto squads = land.movement.squads();
    bool found = false;
    for (const auto& member : land.movement.members()) {
        if (member.squad >= squads.size() || squads[member.squad].object != entry.host) continue;
        if (!stationary(member)) return false;
        found = true;
    }
    return found;
}

bool walk_finished(const LandSession& land, const LandMovingSquad& squad) {
    if (land.searches.contains(squad.object)) return false;
    if (squad.formation != 0 && land.formations.contains(squad.formation)) return false;
    return squad.order == LandMoveOrder::idle || squad.order == LandMoveOrder::dropped
        || squad.order == LandMoveOrder::reached;
}

Fixed entrant_extent(const LandSession& land, const std::size_t squad_index) {
    Fixed largest;
    for (const auto& member : land.movement.members())
        if (member.squad == squad_index) largest = std::max(largest, member.profile.radius);
    return largest;
}

bool resident(const LandGarrisonEntry& entry) {
    return entry.phase == LandGarrisonPhase::inside || entry.phase == LandGarrisonPhase::waiting_exit;
}

// G-03: the slot cost of the host's committed occupants. Pending entrants are not counted.
std::uint64_t occupied_slots(const LandSession& land, const EntityId host) {
    std::uint64_t used{};
    for (const auto& pair : land.garrison_entries)
        if (pair.second.host == host && resident(pair.second)) used += pair.second.value;
    return used;
}

void order_live(std::vector<LiveUnit>& live, const EntityId object, const OrderKind kind, const std::uint64_t tick) {
    if (auto* unit = land_live_unit(live, object)) {
        unit->state.order = Order{};
        unit->state.order.kind = kind;
        unit->state.order.issued_tick = tick;
    }
}

// The squad leaves its walk: no pending search, formation or path (the same acts as a stop order).
void stop_squad(LandSession& land, std::vector<LiveUnit>& live, const EntityId squad_id, const std::uint64_t tick) {
    const auto squads = land.movement.squads();
    const auto found = std::find_if(squads.begin(), squads.end(),
        [squad_id](const LandMovingSquad& row) { return row.object == squad_id; });
    if (found == squads.end()) return;
    const auto index = static_cast<std::size_t>(found - squads.begin());
    release_land_formation_member(land, squad_id);
    land.searches.erase(squad_id);
    static_cast<void>(land.movement.drop_order(index));
    static_cast<void>(land.movement.set_formation(index, 0, {}));
    order_live(live, squad_id, OrderKind::stop, tick);
    for (const auto& member : land.movement.members())
        if (member.squad == index) order_live(live, member.object, OrderKind::stop, tick);
}

// G-04: a transport host stops moving before anything enters or leaves it. LR13-26: a hovering one also comes down. Both
// happen once, when the order is accepted: a later move raises it again, also while a squad is still on its way.
void stop_host(LandSession& land, std::vector<LiveUnit>& live, const EntityId host, const TypeId type, const std::uint64_t tick) {
    if (const auto* data = land_garrison_data(land, type); data && data->hovering) land.movement.lower_hover(host);
    const auto* member = find_member(land, host);
    if (!member) {
        if (!land.static_roots.contains(host)) stop_squad(land, live, host, tick);
        return;
    }
    const auto squads = land.movement.squads();
    // A stationary builder already stopped. Keep its transition's original stop tick.
    if (member->squad >= squads.size() || land.movement.builder_locked(member->squad)) return;
    stop_squad(land, live, squads[member->squad].object, tick);
}

} // namespace

const units::LandGarrisonData* land_garrison_data(const LandSession& land, const TypeId type) noexcept {
    const auto& rows = land.content.garrisons;
    const auto found = std::lower_bound(rows.begin(), rows.end(), type,
        [](const LandSessionContent::GarrisonBinding& row, const TypeId id) { return row.type < id; });
    return found != rows.end() && found->type == type ? &found->data : nullptr;
}

LiveUnit* land_live_unit(std::vector<LiveUnit>& live, const EntityId id) noexcept {
    const auto found = std::lower_bound(live.begin(), live.end(), id,
        [](const LiveUnit& row, const EntityId key) { return row.state.entity_id < key; });
    return found != live.end() && found->state.entity_id == id ? &*found : nullptr;
}

const LiveUnit* land_live_unit(const std::vector<LiveUnit>& live, const EntityId id) noexcept {
    const auto found = std::lower_bound(live.begin(), live.end(), id,
        [](const LiveUnit& row, const EntityId key) { return row.state.entity_id < key; });
    return found != live.end() && found->state.entity_id == id ? &*found : nullptr;
}

void land_garrison_owner_changed(LandSession& land, std::vector<LiveUnit>& live, const EntityId object,
    const PlayerId owner, const std::span<const SnapshotPlayer> players, const CombatTable& combat, const std::uint64_t tick) {
    // LC-97: admission and restore require an own or allied host. Only a walk or fade can still be cancelled.
    std::erase_if(land.garrison_entries, [&](const auto& row) {
        const auto& entry = row.second;
        if (resident(entry) || (entry.host != object && entry.entrant != object)) return false;
        const auto* other = land_live_unit(live, entry.host == object ? entry.entrant : entry.host);
        if (!other || players_allied(players, owner, other->state.owner, &combat)) return false;
        stop_squad(land, live, entry.entrant, tick);
        return true;
    });
}

bool land_garrison_keeps_weapons(const LandSession& land, const LandGarrisonEntry& entry) noexcept {
    return land.static_roots.contains(entry.host);
}

LandOccupantFire land_garrison_splice_occupants(const LandSession& land, std::vector<LiveUnit>& roster) {
    LandOccupantFire fire;
    std::vector<LiveUnit> copies;
    for (const auto& [id, entry] : land.garrison_entries) {
        if (!resident(entry) || !land_garrison_keeps_weapons(land, entry)) continue;
        const auto* host = land_live_unit(roster, entry.host);
        if (host == nullptr || !entry.detached) continue;
        LandOccupantFire::Squad squad;
        squad.entrant = id;
        // The roster keeps the order the squad walked in with: its first member leads the shared target (Q1).
        for (const auto& member : entry.detached->members) {
            const auto slot = static_cast<std::size_t>(std::find_if(entry.hidden.begin(), entry.hidden.end(),
                [&member](const LiveUnit& row) { return row.state.entity_id == member.object; }) - entry.hidden.begin());
            if (slot >= entry.hidden.size() || !entry.hidden[slot].combat) continue;
            squad.roster.push_back(member.object);
            fire.ids.push_back({member.object, fire.squads.size(), slot});
            // LG-MUZZLE: a shot starts where the occupant is, at the host; the gun bones are not hosted.
            copies.push_back(entry.hidden[slot]);
            copies.back().state.position = host->state.position;
        }
        if (!squad.roster.empty()) fire.squads.push_back(std::move(squad));
    }
    if (copies.empty()) {
        fire.squads.clear();
        return fire;
    }
    std::vector<std::size_t> order(copies.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&copies](const std::size_t a, const std::size_t b) {
        return copies[a].state.entity_id < copies[b].state.entity_id; });
    std::vector<LandOccupantFire::Shooter> sorted;
    sorted.reserve(order.size());
    const auto old_size = roster.size();
    for (const auto i : order) {
        sorted.push_back(fire.ids[i]);
        roster.push_back(std::move(copies[i]));
    }
    fire.ids = std::move(sorted);
    std::inplace_merge(roster.begin(), roster.begin() + static_cast<std::ptrdiff_t>(old_size), roster.end(),
        [](const LiveUnit& a, const LiveUnit& b) { return a.state.entity_id < b.state.entity_id; });
    return fire;
}

void land_garrison_restore_occupants(LandSession& land, std::vector<LiveUnit>& roster, const LandOccupantFire& fire) {
    std::size_t next = 0, write = 0;
    for (std::size_t read = 0; read < roster.size(); ++read) {
        const auto id = roster[read].state.entity_id;
        while (next < fire.ids.size() && fire.ids[next].id < id) ++next;
        if (next < fire.ids.size() && fire.ids[next].id == id) {
            const auto& shooter = fire.ids[next];
            const auto entry = land.garrison_entries.find(fire.squads[shooter.squad].entrant);
            if (entry != land.garrison_entries.end() && shooter.slot < entry->second.hidden.size()
                && entry->second.hidden[shooter.slot].state.entity_id == id) {
                // The record keeps the host position it fired from; the exit sets the real one.
                entry->second.hidden[shooter.slot] = std::move(roster[read]);
            }
            continue;
        }
        if (write != read) roster[write] = std::move(roster[read]);
        ++write;
    }
    roster.erase(roster.begin() + static_cast<std::ptrdiff_t>(write), roster.end());
}

namespace {
// Shared by the completed-world selection query and execution. Capacity remains a later
// service check (G-03/04), so approaching squads never reserve slots.
const units::LandGarrisonData* boarding_candidate(const LandSession& land, const EntityId id, const TypeId type,
    const EntityId host, const units::LandGarrisonData& host_data, const LandMovingMember* host_member,
    const Pose& pose, const bool check_jump) {
    const auto* data = land_garrison_data(land, type);
    // LC-38: a walk or fade toward a host does not bar a new garrison order; the order replaces it.
    const auto entry = land.garrison_entries.find(id);
    if (!data || !data->entrant || id == host
        || (entry != land.garrison_entries.end() && entry->second.phase != LandGarrisonPhase::moving
            && entry->second.phase != LandGarrisonPhase::fading)
        || !units::land_garrison_compatible(host_data, *data)) return nullptr;
    const auto squads = land.movement.squads();
    const auto squad = std::find_if(squads.begin(), squads.end(),
        [id](const LandMovingSquad& row) { return row.object == id; });
    if (squad == squads.end() || squad->maximum_speed <= Fixed{}) return nullptr;
    // A squad cannot enter a vehicle it is itself part of.
    const auto index = static_cast<std::size_t>(squad - squads.begin());
    if ((host_member && host_member->squad == index) || (check_jump && land_squad_jumping(land, index))) return nullptr;
    const auto request = land.requests.find(id);
    if (request == land.requests.end()) return nullptr;
    // G-02, LC-97: a hovering host must stand on open ground: the cell under it, for its own movement class.
    if (host_data.hovering) {
        LandPlacementQuery query;
        query.mask = host_member ? host_member->mask : request->second.mask;
        query.from = pose.position; query.desired = pose.position;
        if (land_find_open_position(land.occupancy, query).status != LandPlacementStatus::exact) return nullptr;
    }
    return data;
}
} // namespace

std::optional<Vec2> land_garrison_entrance(const LandSession& land, const std::vector<LiveUnit>& live,
    const LandGarrisonEntry& entry) {
    const auto* data = land_garrison_data(land, entry.host_type);
    const auto* host = land_live_unit(live, entry.host);
    const auto pose = host ? state_pose(host->state) : std::nullopt;
    return data && pose ? entrance_point(*data, *pose, entry.bone) : std::nullopt;
}

namespace {
// LG-BONEPICK (WLPA-48, LR8-05): the entrance bone is the one nearest the entrant when the order is taken. The command's
// bone stays when the host has no placed bones.
std::uint32_t nearest_entrance(const units::LandGarrisonData& data, const Pose& pose, const Vec2 from,
    const std::uint32_t requested) {
    auto best = requested;
    std::optional<Fixed> nearest;
    for (std::uint32_t bone = 0; bone < data.bones.size(); ++bone) {
        const auto point = bone_point(data, pose, bone);
        Vec2 delta;
        Fixed distance;
        if (!point || !math::try_subtract(point->x, from.x, delta.x) || !math::try_subtract(point->y, from.y, delta.y)
            || !math::try_length(delta, distance) || (nearest && distance >= *nearest)) continue;
        nearest = distance;
        best = bone;
    }
    return best;
}
} // namespace

std::vector<EntityId> admit_land_garrison(LandSession& land, std::vector<LiveUnit>& live, const PlayerId issuer,
    const PlayerCommand& command, const LandGarrisonPayload& payload, const std::span<const SnapshotPlayer> players, const CombatTable& combat,
    const std::uint64_t tick, bool& refused_spawn) {
    std::vector<EntityId> accepted;
    const auto* host = land_live_unit(live, payload.host);
    const auto* host_data = host != nullptr ? land_garrison_data(land, host->state.type_id) : nullptr;
    // LR8-18: the host is the issuer's or an ally's.
    if (host_data == nullptr || !host_data->host || !players_allied(players, issuer, host->state.owner, &combat)) return accepted;
    if (host->script_view && is_land_console_spawn(host->script_view->identity)) {
        refused_spawn = true;
        return accepted;
    }
    const auto host_pose = state_pose(host->state);
    if (!host_pose) return accepted;
    const auto* host_member = find_member(land, payload.host);
    const auto host_type = host->state.type_id;
    for (const auto id : command.units) {
        const auto* unit = land_live_unit(live, id);
        if (!unit || unit->state.owner != issuer) continue;
        // Keep console creations on the map and leave their current orders alone, even in a mixed selection.
        if (unit->script_view && is_land_console_spawn(unit->script_view->identity)) {
            refused_spawn = true;
            continue;
        }
        // session_land has already filtered jumping squads and reported the refusal.
        const auto* data = boarding_candidate(land, id, unit->state.type_id, payload.host, *host_data,
            host_member, *host_pose, false);
        if (!data) continue;
        LandGarrisonEntry entry;
        const auto squads = land.movement.squads();
        const auto squad = std::find_if(squads.begin(), squads.end(),
            [id](const LandMovingSquad& row) { return row.object == id; });
        entry.entrant = id; entry.host = payload.host; entry.host_type = host_type;
        entry.bone = nearest_entrance(*host_data, *host_pose, squad->position, payload.bone);
        entry.value = data->value; entry.hovering_host = host_data->hovering;
        entry.host_position = host_pose->position; entry.host_facing = host_pose->turns;
        land.cancel_boarding(id);
        land.garrison_entries.emplace(id, std::move(entry));
        accepted.push_back(id);
    }
    if (!accepted.empty()) stop_host(land, live, payload.host, host_type, tick);
    return accepted;
}

bool land_garrison_occupies(const LandGarrisonEntry& entry, const PlayerId player) {
    return entry.phase == LandGarrisonPhase::inside && std::any_of(entry.hidden.begin(), entry.hidden.end(),
        [&](const auto& unit) { return unit.state.entity_id == entry.entrant && unit.state.owner == player; });
}

std::size_t admit_land_unload(LandSession& land, std::vector<LiveUnit>& live, const PlayerId issuer,
    const PlayerCommand& command, const LandUnloadPayload& payload, const std::span<const SnapshotPlayer> players, const CombatTable& combat,
    const std::uint64_t tick) {
    if (command.units.size() != 1) return 0;
    const auto host_id = command.units.front();
    const auto* host = land_live_unit(live, host_id);
    // LR8-18: on an ally's host a player releases only their own occupants.
    if (host == nullptr || !players_allied(players, issuer, host->state.owner, &combat)) return 0;
    const bool owns_host = host->state.owner == issuer;
    const auto host_type = host->state.type_id;
    std::size_t accepted = 0;
    for (auto& pair : land.garrison_entries) {
        auto& entry = pair.second;
        if (entry.host != host_id || entry.phase != LandGarrisonPhase::inside) continue;
        if (!payload.all && pair.first != payload.occupant) continue;
        if (!owns_host && !land_garrison_occupies(entry, issuer)) continue;
        entry.phase = LandGarrisonPhase::waiting_exit;
        ++accepted;
    }
    if (accepted != 0) stop_host(land, live, host_id, host_type, tick);
    return accepted;
}

namespace {

// What the read half decided for one entry; the ordered commit carries it out.
struct Decision {
    enum class Kind : std::uint8_t { keep, cancel, fade, leave, walk } kind{Kind::keep};
    Vec2 destination{};
};

// The hard radius an occupant looks for its place outside with (WLPA-25).
math::Fixed exit_radius(const LandGarrisonEntry& entry) {
    const auto hard = entry.detached ? LandMovement::hard_radius(*entry.detached) : std::nullopt;
    return hard.value_or(entry.request.radius);
}

// The ground an occupant needs at its exit spot. No other object is tested.
LandPlacementQuery exit_query(const LandGarrisonEntry& entry, const ExitPlan& plan) {
    LandPlacementQuery query;
    query.mask = entry.request.mask; query.from = plan.start; query.desired = plan.destination;
    query.occupation_width = entry.request.occupation_width; query.footprint = entry.request.radius;
    return query;
}

// LC-98: whether the selection is this own or allied host with an occupant the player may order out.
bool unload_offered(const LandSession& land, const PlayerId player, const std::span<const SnapshotPlayer> players, const CombatTable& combat,
    const UnitState& host, const std::span<const EntityId> selected) {
    const auto* data = land_garrison_data(land, host.type_id);
    if (!data || !data->host || !players_allied(players, player, host.owner, &combat)) return false;
    const auto* member = find_member(land, host.entity_id);
    const auto squads = land.movement.squads();
    if (member && member->squad >= squads.size()) return false;
    const auto root = member ? squads[member->squad].object : host.entity_id;
    if (selected.size() != 1 || selected.front() != root) return false;
    return std::any_of(land.garrison_entries.begin(), land.garrison_entries.end(), [&](const auto& row) {
        return row.second.host == host.entity_id && row.second.phase == LandGarrisonPhase::inside
            && (host.owner == player || land_garrison_occupies(row.second, player)); });
}

// LR8-09, LR8-12: a player's unload of a whole vehicle needs a good exit spot for every occupant, whoever owns it and also
// when it already waits to leave: open ground in the zone the host stands in, whatever other object is there. A structure
// has no such test. The spot is judged from where the host is now, also while it moves.
// LC-98: a passenger card supplies just the resident it would release.
bool exits_open(const CombatTable& table, const LandSession& land, const UnitState& host,
    const LandGarrisonEntry* passenger = nullptr) {
    const auto* data = land_garrison_data(land, host.type_id);
    if (!data) return false;
    if (data->structure) return true; // A static binding can also host a vehicle or hover container.
    const auto pose = state_pose(host);
    if (!pose) return false;
    LandZoneCache zones; // a click only: built for the occupants' own movement classes
    const auto open = [&](const LandGarrisonEntry& entry) {
        const auto plan = exit_plan(*data, *pose, entry.bone, host_extent(table, host.type_id));
        if (!plan) return false;
        auto query = exit_query(entry, *plan);
        query.from = pose->position; // an occupant is where its host is
        zones.prepare(land.occupancy, std::span{&query.mask, 1});
        query.zones = zones.find(query.mask);
        return land_find_open_position(land.occupancy, query).status == LandPlacementStatus::exact;
    };
    if (passenger) return open(*passenger);
    for (const auto& [id, entry] : land.garrison_entries) {
        if (entry.host == host.entity_id && resident(entry) && !open(entry)) return false;
    }
    return true;
}

// Worker half: pure reads of the retained session, the live roster and the combat table.
Decision evaluate_entry(const CombatTable& table, const LandSession& land, const std::vector<LiveUnit>& live,
    const LandGarrisonEntry& entry, const std::uint64_t tick) {
    Decision decision;
    if (entry.phase == LandGarrisonPhase::inside) return decision;
    const auto* data = land_garrison_data(land, entry.host_type);
    const auto* host = land_live_unit(live, entry.host);
    if (entry.phase == LandGarrisonPhase::waiting_exit) {
        // A dead host is resolved by the death-phase release, not here.
        if (data == nullptr || host == nullptr) return decision;
        const auto pose = state_pose(host->state);
        if (!pose || !host_stationary(land, entry, *pose)) return decision;
        const auto plan = exit_plan(*data, *pose, entry.bone, host_extent(table, entry.host_type));
        if (!plan) return decision;
        // LG-EXITSPOT: the exit spot is legal when the land placement query accepts it as it stands.
        if (land_find_open_position(land.occupancy, exit_query(entry, *plan)).status == LandPlacementStatus::exact) {
            decision.kind = Decision::Kind::leave;
            decision.destination = plan->destination;
        }
        return decision;
    }
    const auto squads = land.movement.squads();
    const auto squad = std::find_if(squads.begin(), squads.end(),
        [&entry](const LandMovingSquad& row) { return row.object == entry.entrant; });
    // The host or the entrant is gone, or the host has no room for this entrant: the command is cleared (G-04).
    if (data == nullptr || host == nullptr || squad == squads.end()
        || occupied_slots(land, entry.host) + entry.value > data->slots) {
        decision.kind = Decision::Kind::cancel;
        return decision;
    }
    // LR11-41: boarding takes the whole squad record, so a squad that left a burner behind stays outside. In the
    // original only the others board: leaving the squad for good is not modelled yet.
    const auto index = static_cast<std::size_t>(squad - squads.begin());
    const auto burners = land.standing_burners();
    if (!burners.empty() && land.movement.member_count(index) > 1
        && std::any_of(land.movement.members().begin(), land.movement.members().end(), [&](const auto& member) {
            return member.squad == index && std::binary_search(burners.begin(), burners.end(), member.object);
        })) {
        decision.kind = Decision::Kind::cancel;
        return decision;
    }
    if (entry.phase == LandGarrisonPhase::fading) return decision;
    auto pose = state_pose(host->state);
    // G-04: movement published the landing body. Poll the member's last flight position before the next jump step.
    const auto motion = land.ability_motion.find(entry.host);
    if (pose && motion != land.ability_motion.end() && motion->second.jump_phase == 2) {
        const auto& position = motion->second.jump_position;
        pose->position = {position.x, position.y};
    }
    const auto target = pose ? entrance_point(*data, *pose, entry.bone) : std::nullopt;
    Vec2 delta;
    Fixed distance;
    if (!target || !math::try_subtract(target->x, squad->position.x, delta.x)
        || !math::try_subtract(target->y, squad->position.y, delta.y) || !math::try_length(delta, distance)) {
        decision.kind = Decision::Kind::cancel;
        return decision;
    }
    const auto extent = entrant_extent(land, static_cast<std::size_t>(squad - squads.begin()));
    Fixed outside, allowance;
    if (!math::try_subtract(distance, extent, outside)) {
        decision.kind = Decision::Kind::cancel;
        return decision;
    }
    if (outside <= data->radius) {
        decision.kind = Decision::Kind::fade;
        return decision;
    }
    // LC-38: an order whose walk found no reachable spot near the entrance stays, and the walk is tried again once more than
    // two seconds have passed. The squad's earlier walk runs on meanwhile.
    if (entry.unplanned) {
        if (tick - *entry.unplanned > 2U * logical_frames_per_second) decision.kind = Decision::Kind::walk;
        return decision;
    }
    if (!walk_finished(land, *squad)) return decision;
    // LG-DOOR: a walk that ended short because the host's own footprint blocks the target counts as arrived when the squad
    // stands within the entrance radius plus the host's footprint. LG-REPATH: otherwise the walk is not re-ordered.
    if (math::try_add(data->radius, host_extent(table, entry.host_type), allowance) && outside <= allowance)
        decision.kind = Decision::Kind::fade;
    else decision.kind = Decision::Kind::cancel;
    return decision;
}

// G-05: the entrant leaves movement and the live roster. Its squad record and live rows are kept in the entry and its members
// are nested on the host as carried objects. Returns false (nothing changed) when the entrant cannot be taken in.
bool enter_host(LandSession& land, std::vector<LiveUnit>& live, LandGarrisonEntry& entry, const std::uint64_t tick,
    std::vector<EntityId>& purged) {
    const auto squads = land.movement.squads();
    const auto squad = std::find_if(squads.begin(), squads.end(),
        [&entry](const LandMovingSquad& row) { return row.object == entry.entrant; });
    const auto* destination = land_live_unit(live, entry.host);
    if (squad == squads.end() || !destination
        || (destination->script_view && is_land_console_spawn(destination->script_view->identity))) return false;
    const auto index = static_cast<std::size_t>(squad - squads.begin());
    std::vector<EntityId> ids{entry.entrant};
    for (const auto& member : land.movement.members()) if (member.squad == index) ids.push_back(member.object);
    // Check the final membership before stopping or detaching anything, including after a restore.
    for (const auto id : ids) {
        const auto* unit = land_live_unit(live, id);
        if (!unit || (unit->script_view && is_land_console_spawn(unit->script_view->identity))) return false;
        // G-05: a resident needs its host in the live roster. It may have boarded earlier in this commit.
        if (!unit->state.contained.empty() && std::any_of(land.garrison_entries.begin(), land.garrison_entries.end(),
                [id](const auto& row) { return row.second.host == id && resident(row.second); })) return false;
    }
    stop_squad(land, live, entry.entrant, tick);
    auto detached = land.movement.detach_squad(entry.entrant);
    if (!detached) return false;
    if (const auto request = land.requests.find(entry.entrant); request != land.requests.end()) {
        entry.request = request->second;
        land.requests.erase(request);
    }
    if (const auto held = land.combat_state.targets.find(entry.entrant); held != land.combat_state.targets.end()) {
        entry.target = held->second;
        land.combat_state.targets.erase(held);
    }
    entry.hidden.clear();
    for (const auto id : ids) {
        const auto at = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& row, const EntityId key) { return row.state.entity_id < key; });
        entry.hidden.push_back(std::move(*at));
        live.erase(at);
    }
    std::sort(entry.hidden.begin(), entry.hidden.end(),
        [](const LiveUnit& a, const LiveUnit& b) { return a.state.entity_id < b.state.entity_id; });
    // WHE-06/07: the members are limbo identities of the host; a structure keeps their combat state (PR 2 reads it).
    auto* host = land_live_unit(live, entry.host);
    const bool structure = land_garrison_keeps_weapons(land, entry);
    for (const auto& member : detached->members) {
        CarriedObject rider;
        rider.entity_id = member.object;
        const auto* hidden = std::find_if(entry.hidden.data(), entry.hidden.data() + entry.hidden.size(),
            [&member](const LiveUnit& row) { return row.state.entity_id == member.object; });
        rider.type_id = hidden->state.type_id;
        if (member.source.unique_ground_unit.empty()) {
            rider.named_hero = member.source.named_hero; rider.generic_hero = member.source.generic_hero;
        }
        // LC-43a: copy the vehicle's passenger after containment so a structure preserves
        // only the vehicle's combat state. The hidden unit keeps the original for exit.
        if (contain_object(host->state, rider, structure))
            host->state.contained.back().members = hidden->state.contained;
        purged.push_back(member.object);
    }
    purged.push_back(entry.entrant);
    entry.detached = std::move(detached);
    entry.phase = LandGarrisonPhase::inside;
    for (const auto& unit : entry.hidden) land.change_resident(unit.state, true);
    return true;
}

// G-07: the entrant returns to movement and the live roster at `destination`.
bool leave_host(LandSession& land, std::vector<LiveUnit>& live, LandGarrisonEntry& entry, const Vec2 destination) {
    if (!entry.detached) return false;
    std::vector<EntityId> riders;
    for (const auto& unit : entry.hidden) riders.push_back(unit.state.entity_id);
    auto copy = *entry.detached;
    if (!land.movement.restore_squad(std::move(copy), destination)) return false;
    entry.request.start = destination;
    land.requests[entry.entrant] = entry.request;
    land.combat_state.targets[entry.entrant] = entry.target;
    if (auto* host = land_live_unit(live, entry.host))
        std::erase_if(host->state.contained, [&riders](const CarriedObject& rider) {
            return std::find(riders.begin(), riders.end(), rider.entity_id) != riders.end(); });
    const auto& terrain = land.occupancy.terrain();
    const auto squads = land.movement.squads();
    for (auto& unit : entry.hidden) {
        land.change_resident(unit.state, false);
        Vec2 position;
        Fixed facing;
        if (const auto* member = find_member(land, unit.state.entity_id)) {
            position = member->position; facing = member->hull_facing();
        } else {
            const auto root = std::find_if(squads.begin(), squads.end(),
                [&unit](const LandMovingSquad& row) { return row.object == unit.state.entity_id; });
            if (root == squads.end()) continue;
            position = root->position; facing = root->facing;
        }
        Fixed degrees;
        if (math::try_multiply(facing, Fixed::from_raw(360 * Fixed::scale), degrees)) {
            if (const auto rotation = yaw_rotation(degrees)) unit.state.rotation = rotation.value();
        }
        unit.state.position = {position.x, position.y, terrain.height_at(position.x, position.y).value_or(Fixed{})};
        unit.state.order = Order{};
        const auto at = std::lower_bound(live.begin(), live.end(), unit.state.entity_id,
            [](const LiveUnit& row, const EntityId key) { return row.state.entity_id < key; });
        live.insert(at, std::move(unit));
    }
    entry.hidden.clear();
    entry.detached.reset();
    return true;
}

} // namespace
} // namespace eawr::sim::tactical::session_detail

namespace eawr::sim::tactical {

std::vector<LandPassengerView> TacticalSession::Impl::land_passenger_views() const {
    std::vector<LandPassengerView> result;
    if (!land) return result;
    for (const auto& [id, entry] : land->garrison_entries) {
        if (!session_detail::resident(entry)) continue;
        auto& row = result.emplace_back();
        row.host = entry.host;
        row.entrant = id;
        row.slots = entry.value;
        for (const auto& unit : entry.hidden) {
            if (unit.state.entity_id == id) {
                row.type = unit.state.type_id;
                row.owner = unit.state.owner;
            } else if (unit.durability) {
                const auto* profile = health_profile(unit);
                row.bodies.push_back({unit.state.type_id, unit.durability->hull, profile ? profile->max_hull : math::Fixed{}});
            }
        }
    }
    // LC-98: per host, the squad that boarded last comes first (observed card order). The host's riders are kept in
    // boarding order.
    const auto& stored = std::as_const(registry);
    const auto boarded = [&](const LandPassengerView& row) {
        const auto found = handles.find(row.host);
        const auto* carried = found == handles.end() ? nullptr : stored.try_get<CarriedHeroes>(found->second);
        const auto entry = land->garrison_entries.find(row.entrant);
        if (!carried || entry == land->garrison_entries.end()) return std::size_t{0};
        for (std::size_t i = 0; i < carried->value.size(); ++i)
            for (const auto& unit : entry->second.hidden)
                if (unit.state.entity_id == carried->value[i].entity_id) return i + 1;
        return std::size_t{0};
    };
    std::vector<std::pair<std::size_t, LandPassengerView>> ordered;
    for (auto& row : result) ordered.emplace_back(boarded(row), std::move(row));
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        return a.second.host != b.second.host ? a.second.host < b.second.host : a.first > b.first;
    });
    result.clear();
    for (auto& row : ordered) result.push_back(std::move(row.second));
    return result;
}

bool TacticalSession::land_passenger_exit_open(const EntityId host, const EntityId occupant) const {
    using namespace session_detail;
    if (!impl_->land) return false;
    const auto& land = *impl_->land;
    const auto found = land.garrison_entries.find(occupant);
    if (found == land.garrison_entries.end() || found->second.host != host || !resident(found->second)) return false;
    const auto state = unit_state(host);
    return state && exits_open(impl_->combat, land, *state, &found->second);
}

std::vector<EntityId> TacticalSession::land_garrison_units(const PlayerId player, const EntityId host,
    const OrderKind order, const std::span<const EntityId> selected) const {
    using namespace session_detail;
    if (!impl_->land || selected.empty() || host == invalid_entity_id) return {};
    const auto& land = *impl_->land;
    const auto state = unit_state(host);
    if (!state || !impl_->allied(player, state->owner)) return {};
    if (order == OrderKind::land_unload) {
        // A moving host is eligible. The actual command stops it and G-07 waits for a legal exit.
        if (!unload_offered(land, player, impl_->snapshot_players, impl_->combat, *state, selected)
            || !exits_open(impl_->combat, land, *state)) return {};
        return {host};
    }
    if (order != OrderKind::land_garrison) return {};
    const auto* data = land_garrison_data(land, state->type_id);
    if (!data || !data->host) return {};
    const auto* member = find_member(land, host);
    if (member && member->squad >= land.movement.squads().size()) return {};
    // As in admit_land_garrison, a console creation cannot hide a real squad.
    const auto& registry = std::as_const(impl_->registry);
    const auto destination = impl_->handles.find(host);
    if (destination == impl_->handles.end()) return {};
    const auto* host_view = registry.try_get<ScriptView>(destination->second);
    if (host_view && is_land_console_spawn(host_view->value.identity)) return {};
    const auto pose = state_pose(*state);
    if (!pose) return {};
    std::vector<EntityId> accepted;
    for (const auto id : selected) {
        const auto found = impl_->handles.find(id);
        if (found == impl_->handles.end()) continue;
        const auto& identity = registry.get<Identity>(found->second);
        const auto* view = registry.try_get<ScriptView>(found->second);
        if (identity.owner != player || (view && is_land_console_spawn(view->value.identity))) continue;
        if (!boarding_candidate(land, id, identity.type_id, host, *data, member, *pose, true)) continue;
        accepted.push_back(id);
    }
    return accepted;
}

LandGarrisonPointer TacticalSession::land_garrison_pointer(const PlayerId player, const EntityId host,
    const std::span<const EntityId> selected) const {
    using namespace session_detail;
    if (!impl_->land) return LandGarrisonPointer::none;
    const auto& land = *impl_->land;
    const auto state = unit_state(host);
    // LR8-20: the pointer does not ask whether the exits are open; the click does (LR8-09).
    if (state && unload_offered(land, player, impl_->snapshot_players, impl_->combat, *state, selected)) return LandGarrisonPointer::leave;
    const auto entrants = land_garrison_units(player, host, OrderKind::land_garrison, selected);
    if (entrants.empty()) return LandGarrisonPointer::none;
    const auto* data = land_garrison_data(land, state->type_id);
    const auto used = occupied_slots(land, host);
    // LR8-20: room for one of them, an exact fit included; pending entrants reserve nothing.
    for (const auto id : entrants) {
        const auto unit = unit_state(id);
        const auto* entrant = unit ? land_garrison_data(land, unit->type_id) : nullptr;
        if (entrant && used + entrant->value <= data->slots) return LandGarrisonPointer::enter;
    }
    return LandGarrisonPointer::none;
}

const units::LandGarrisonData* TacticalSession::land_garrison_rule(const TypeId type) const noexcept {
    return impl_->land ? session_detail::land_garrison_data(*impl_->land, type) : nullptr;
}

EntityId TacticalSession::land_garrison_host(const EntityId object) const {
    using namespace session_detail;
    if (!impl_->land) return invalid_entity_id;
    const auto& land = *impl_->land;
    const auto hosts = [&](const EntityId id) {
        const auto state = unit_state(id);
        const auto* data = state ? land_garrison_data(land, state->type_id) : nullptr;
        return data != nullptr && data->host;
    };
    // The company row of a single vehicle repeats its member's: the member is the physical host.
    const auto squads = land.movement.squads();
    for (const auto& member : land.movement.members())
        if (member.squad < squads.size() && squads[member.squad].object == object && hosts(member.object)) return member.object;
    return hosts(object) ? object : invalid_entity_id;
}

std::optional<std::int64_t> TacticalSession::land_garrison_room(const EntityId host) const {
    using namespace session_detail;
    if (!impl_->land) return std::nullopt;
    const auto& land = *impl_->land;
    const auto state = unit_state(host);
    const auto* data = state ? land_garrison_data(land, state->type_id) : nullptr;
    if (data == nullptr || !data->host) return std::nullopt;
    const auto pending = std::count_if(land.garrison_entries.begin(), land.garrison_entries.end(), [host](const auto& row) {
        return row.second.host == host && row.second.phase == LandGarrisonPhase::moving; });
    return static_cast<std::int64_t>(data->slots) - static_cast<std::int64_t>(occupied_slots(land, host))
        - static_cast<std::int64_t>(pending);
}

std::vector<TacticalSession::LandGarrisonResident> TacticalSession::land_garrison_residents() const {
    std::vector<LandGarrisonResident> result;
    if (!impl_->land || impl_->land->garrison_entries.empty()) return result;
    for (const auto& passenger : impl_->land_passenger_views()) {
        auto& row = result.emplace_back();
        row.host = passenger.host; row.entrant = passenger.entrant; row.type = passenger.type; row.owner = passenger.owner;
        for (const auto& unit : impl_->land->garrison_entries.at(passenger.entrant).hidden) {
            if (unit.state.entity_id == passenger.entrant) row.position = unit.state.position;
            else row.members.push_back(unit.state.entity_id);
        }
    }
    return result;
}

// The named garrison service seam (frame order FS-47..FS-49, FC-79): one poll per entrant every logical frame (interval 1,
// first deadline 0), after the movement and occupancy commit and before combat. Stock order is per entrant (locomotion, team
// targeting, then garrison), so this single seam is the documented order seam FD-77..FD-79: it runs after all movement, which
// gives every occupant the new host state (FSC-87), and before all combat, which loses the earlier team-targeting boundary
// (FSC-84) and lets all later readers see one side of each containment (FSC-85/86). Per-entry reads run as a
// partitioned phase on the retained session (immutable inputs, disjoint decision slots); the commit is serial in ascending
// entrant id, which also decides a race for the last slot deterministically. Entries are sparse (only squads under a
// garrison order), so the serial commit is not a per-entity loop.
core::Result<void> TacticalSession::Impl::land_garrison_service(std::vector<LiveUnit>& live, const PartitionExecutor& executor,
    std::vector<EntityId>& unloaded) {
    using namespace session_detail;
    auto& state = *land;
    if (state.garrison_entries.empty()) return core::Result<void>::success();
    core::tick_profile::Scope scope("land-garrison");
    std::vector<EntityId> ids;
    ids.reserve(state.garrison_entries.size());
    for (const auto& pair : state.garrison_entries) ids.push_back(pair.first);
    std::vector<Decision> decisions(ids.size());
    {
        const auto& view = state;
        const auto& roster = live;
        const auto read = executor.execute_phase("land-garrison-read", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, ids.size());
            for (auto i = range.begin; i < range.end; ++i)
                decisions[i] = evaluate_entry(combat, view, roster, view.garrison_entries.at(ids[i]), completed_tick);
        });
        if (!read) return read;
    }
    const auto tick = completed_tick;
    std::vector<EntityId> purged;
    LandSpawnFilter taken; // exit spots given out this tick: the read half saw none of them
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto found = state.garrison_entries.find(ids[i]);
        if (found == state.garrison_entries.end()) continue;
        auto& entry = found->second;
        const auto& decision = decisions[i];
        if (resident(entry)) {
            if (const auto* host = land_live_unit(live, entry.host)) {
                if (const auto pose = state_pose(host->state)) { entry.host_position = pose->position; entry.host_facing = pose->turns; }
            }
            if (entry.phase == LandGarrisonPhase::waiting_exit && decision.kind == Decision::Kind::leave) {
                // Occupants leaving in the same tick must not share a spot: the next open spot clear of those placed.
                auto spot = decision.destination;
                if (!taken.bodies.empty()) {
                    taken.radius = entry.request.radius;
                    LandPlacementQuery query;
                    query.mask = entry.request.mask; query.from = spot; query.desired = spot;
                    query.radius = exit_radius(entry); query.occupation_width = entry.request.occupation_width;
                    query.footprint = entry.request.radius; query.filter = &taken;
                    const auto placement = land_find_open_position(state.occupancy, query);
                    if (placement.status == LandPlacementStatus::none) continue;
                    spot = placement.position;
                }
                if (leave_host(state, live, entry, spot)) {
                    taken.bodies.push_back({spot, entry.request.radius});
                    unloaded.push_back(entry.entrant);
                    state.garrison_entries.erase(found);
                }
            }
            continue;
        }
        if (decision.kind == Decision::Kind::cancel) {
            stop_squad(state, live, entry.entrant, tick);
            state.garrison_entries.erase(found);
            continue;
        }
        if (entry.phase == LandGarrisonPhase::moving) {
            if (decision.kind == Decision::Kind::walk) {
                const auto* host = land_live_unit(live, entry.host);
                const auto door = land_garrison_entrance(state, live, entry);
                const auto squads = state.movement.squads();
                const auto squad = std::find_if(squads.begin(), squads.end(),
                    [&entry](const LandMovingSquad& row) { return row.object == entry.entrant; });
                if (host && door && squad != squads.end() && send_land_squad(state, live,
                        static_cast<std::size_t>(squad - squads.begin()), *door, tick, host->state.position))
                    entry.unplanned.reset();
                else entry.unplanned = tick;
                continue;
            }
            if (decision.kind != Decision::Kind::fade) continue;
            stop_squad(state, live, entry.entrant, tick);
            entry.phase = LandGarrisonPhase::fading;
            entry.unplanned.reset();
            entry.fade_frames = land_garrison_fade_frames;
            continue;
        }
        // Fading: the entrant disappears into the host when the fade ends and a slot is still free (LG-LASTSLOT: the entrant that
        // loses a same-frame race for the last slot is cleared instead of stranded).
        if (entry.fade_frames > 0) --entry.fade_frames;
        if (entry.fade_frames > 0) continue;
        const auto* data = land_garrison_data(state, entry.host_type);
        if (data == nullptr || occupied_slots(state, entry.host) + entry.value > data->slots
            || !enter_host(state, live, entry, tick, purged)) {
            stop_squad(state, live, entry.entrant, tick);
            state.garrison_entries.erase(found);
        }
    }
    if (!purged.empty()) {
        // G-04: without profiles or projectiles combat can skip its missing-host cleanup.
        // Both ID orders read the host before it boarded, so cancel pending arrivals after all commits.
        if (combat.profiles.empty() && projectiles.empty()) {
            std::erase_if(state.garrison_entries, [&](const auto& row) {
                const auto& entry = row.second;
                if (resident(entry) || std::find(purged.begin(), purged.end(), entry.host) == purged.end()) return false;
                stop_squad(state, live, entry.entrant, tick);
                return true;
            });
        }
        // The movement step preserves occupations it does not own as scenery: free the bodies that left.
        std::vector<LandOccupation> keep;
        for (const auto& occupation : state.occupancy.occupations())
            if (std::find(purged.begin(), purged.end(), occupation.object) == purged.end()) keep.push_back(occupation);
        return state.occupancy.commit(keep, executor);
    }
    return core::Result<void>::success();
}

// G-09, FS-50, FD-80, FSC-88: the death commit of the tick: a destroyed host releases its occupants where it stood; a hovering
// transport destroyed off the ground takes them with it (`aloft`). The shared destruction journal has already accounted for the
// carried members of those and skipped the others (Tick::destruction_event asks LandSession::garrison_dies_with_host).
core::Result<void> session_detail::Tick::land_garrison_deaths(std::vector<LiveUnit>& live,
    std::vector<EntityId>& unloaded, const std::span<const EntityId> aloft, const LandPadRemovals* removals) {
    auto& state = *impl_->land;
    std::vector<EntityId> ids;
    for (const auto& [id, entry] : state.garrison_entries) {
        if (removals) {
            // G-04 cancels any approach to a removed static root. Only WBP-32 destruction of
            // the linked structure itself warrants LC-100 release, never replacement or unlink.
            if (!std::binary_search(removals->roots.begin(), removals->roots.end(), entry.host)) continue;
            if (resident(entry) && !removals->sold_children.contains(entry.host)) continue;
            ids.push_back(id);
        } else if (land_live_unit(live, entry.host) == nullptr || (!resident(entry) && !state.requests.contains(id))) {
            ids.push_back(id);
        }
    }
    if (ids.empty()) return core::Result<void>::success();
    // Neither G-07 exits nor combat releases are in this tick's movement occupancy.
    // leave_host saved the actual spot in the request, lost with the last member.
    LandSpawnFilter taken;
    for (const auto id : unloaded) {
        const auto request = state.requests.find(id);
        if (request != state.requests.end())
            taken.bodies.push_back({request->second.start, request->second.radius});
    }
    for (const auto id : ids) {
        const auto found = state.garrison_entries.find(id);
        auto& entry = found->second;
        // G-04: a removal can invalidate a walk or fade after the entrant poll. Cancel before
        // checkpoint publication. A squad lost with its last member already lost its request.
        if (!resident(entry)) {
            if (state.requests.contains(id)) stop_squad(state, live, id, tick);
            state.garrison_entries.erase(found);
            continue;
        }
        const auto* data = land_garrison_data(state, entry.host_type);
        const bool dies_with_host = std::binary_search(aloft.begin(), aloft.end(), id);
        bool released = false;
        if (!dies_with_host && data != nullptr) {
            auto pose = saved_pose(entry);
            // G-09: combat saw the flying member after the resident poll recorded its landing body.
            const auto motion = state.ability_motion.find(entry.host);
            if (motion != state.ability_motion.end() && motion->second.jump_phase == 2) {
                const auto& position = motion->second.jump_position;
                pose.position = {position.x, position.y};
            }
            // U-G6-11 (unverified): the occupants are placed at the nearest legal spot to the normal exit point.
            const auto plan = exit_plan(*data, pose, entry.bone, host_extent(impl_->combat, entry.host_type));
            if (plan) {
                LandPlacementQuery query;
                query.mask = entry.request.mask; query.from = plan->start; query.desired = plan->destination;
                query.radius = exit_radius(entry); query.occupation_width = entry.request.occupation_width;
                query.footprint = entry.request.radius; query.filter = &taken;
                taken.radius = entry.request.radius;
                const auto placement = land_find_open_position(state.occupancy, query);
                if (placement.status != LandPlacementStatus::none && leave_host(state, live, entry, placement.position)) {
                    taken.bodies.push_back({placement.position, entry.request.radius});
                    if (!removals) unloaded.push_back(id);
                    released = true;
                }
            }
        }
        if (!released) {
            state.retire_production_exclusion(entry.entrant, impl_->completed_tick);
            // A host off the ground, or no legal spot at all (LG-DEADEXIT): the occupants are lost with the host. Carried members
            // of a host off the ground were accounted by the destruction journal; the others and the squad roots are accounted here.
            for (const auto& unit : entry.hidden) {
                state.change_resident(unit.state, false);
                track_victory_change(&unit.state, nullptr, true);
                const bool root = unit.state.entity_id == entry.entrant;
                // The ledger sweep already retained these hidden members before the sale release.
                if (removals && !root) impl_->shares.erase(unit.state.entity_id);
                // The destruction journal skipped the entire vehicle tree while release was possible.
                if (!dies_with_host) {
                    const auto lose_rider = [&](auto&& self, const CarriedObject& rider) -> void {
                        for (const auto& member : rider.members) self(self, member);
                        pending_losses_.push_back({unit.state.owner, rider.type_id, PlayerId{}, 1, tick});
                        impacts_->events->push_back(Event{tick, EventKind::unit_destroyed, unit.state.owner, 0, rider.entity_id});
                    };
                    for (const auto& rider : unit.state.contained) lose_rider(lose_rider, rider);
                }
                if (!dies_with_host && !root)
                    pending_losses_.push_back({unit.state.owner, unit.state.type_id, PlayerId{}, 1, tick});
                if (root || !dies_with_host)
                    impacts_->events->push_back(Event{tick, EventKind::unit_destroyed, unit.state.owner, 0, unit.state.entity_id});
            }
        }
        state.garrison_entries.erase(found);
    }
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical
