#include "session_impl.hpp"
#include "session_land_control.hpp"
#include "session_land_garrison.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"
#include "eawr/sim/tactical/space.hpp"

#include <algorithm>
#include <optional>

// Land base shields (docs/behaviour/land-base-shields.md).
namespace eawr::sim::tactical {

namespace {
constexpr std::uint64_t shield_recheck_frames = logical_frames_per_second / 2; // LBS-02

using math::Fixed;
using math::Vec3;

// LBS-07: the world box around a unit's collision box under its placement; nothing without a box.
std::optional<CollisionBox> world_box(const session_detail::LiveUnit& unit, const CombatProfile* profile) {
    if (!profile) return std::nullopt;
    const auto* box = profile->model_collision_box ? &*profile->model_collision_box
        : profile->collision ? &*profile->collision : nullptr;
    if (!box) return std::nullopt;
    const auto placed = session_detail::unit_transform(unit);
    if (!placed) return std::nullopt;
    std::optional<CollisionBox> result;
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 local{corner & 1 ? box->max.x : box->min.x, corner & 2 ? box->max.y : box->min.y,
            corner & 4 ? box->max.z : box->min.z};
        const auto point = math::transform_point(placed.value(), local);
        if (!point) return std::nullopt;
        const auto& p = point.value();
        if (!result) { result = CollisionBox{p, p}; continue; }
        result->min = {std::min(result->min.x, p.x), std::min(result->min.y, p.y), std::min(result->min.z, p.z)};
        result->max = {std::max(result->max.x, p.x), std::max(result->max.y, p.y), std::max(result->max.z, p.z)};
    }
    return result;
}

// The horizontal half diagonal of a box: half the length of its XY diagonal.
std::optional<Fixed> half_diagonal(const CollisionBox& box) {
    Fixed x, y, length;
    if (!math::try_subtract(box.max.x, box.min.x, x) || !math::try_subtract(box.max.y, box.min.y, y)
        || !math::try_length(math::Vec2{x, y}, length)) return std::nullopt;
    return Fixed::from_raw(length.raw() / 2);
}
} // namespace

// LBS-01..04: each live base shield is set when it is first seen and rechecked every half second after that.
// A recheck raises it while its owner is a non-neutral player and it is alive; land has no base power, so a shield that
// needs power counts as powered (LR-POWER). A failed recheck records its tick, and a lowered shield rises again only once
// Base_Shield_Delay_Time has passed since the last one. The upgraded flag is whether a held base shield card reaches the
// owner, and changes only when the state is set.
void TacticalSession::Impl::land_base_shield_service(const std::vector<LiveUnit>& live) {
    auto& rows = land->base_shields;
    const auto& content = land->content;
    if (content.base_shields.empty()) {
        rows.clear();
        return;
    }
    const auto tick = completed_tick;
    const auto upgraded_for = [&](const PlayerId owner) {
        for (const auto& account : ledgers) for (const auto& held : account.completed) {
            if (held.script_identity) continue;
            const auto* card = economy.base_shield_upgrade(held.type);
            if (!card || (card->all_allies ? !allied(account.player, owner) : account.player != owner)) continue;
            const auto holder = std::lower_bound(live.begin(), live.end(), held.station,
                [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; });
            if (holder == live.end() || holder->state.entity_id != held.station
                || (holder->durability && holder->durability->hull.raw() <= 0)
                || !allied(account.player, holder->state.owner)) continue;
            return true;
        }
        return false;
    };
    const auto set = [&](session_detail::LandBaseShield& row, const LiveUnit& unit) {
        const auto player = std::find_if(snapshot_players.begin(), snapshot_players.end(),
            [&](const SnapshotPlayer& entry) { return entry.player_id == unit.state.owner; });
        if (player == snapshot_players.end()) return; // no player state: unchanged
        const bool up = !player->neutral && (!unit.durability || unit.durability->hull.raw() > 0);
        const bool upgraded = upgraded_for(unit.state.owner);
        if (!up) row.down_tick = tick;
        const auto state = up ? session_detail::land_shield_up : session_detail::land_shield_down;
        if (state == row.state && upgraded == row.upgraded) return;
        if (up && row.state == session_detail::land_shield_down
            && static_cast<std::int64_t>(tick - row.down_tick) * math::Fixed::scale < content.base_shield_delay_frames.raw())
            return;
        row.state = state;
        row.upgraded = upgraded;
    };
    std::vector<session_detail::LandBaseShield> next;
    auto old = rows.begin();
    for (const auto& unit : live) {
        if (!content.base_shield(unit.state.type_id)) continue;
        // LBS-03: a dead shield is lowered at once and leaves the list.
        if (unit.durability && unit.durability->hull.raw() <= 0) continue;
        const auto id = unit.state.entity_id;
        while (old != rows.end() && old->object < id) ++old;
        if (old != rows.end() && old->object == id) {
            auto row = *old;
            if ((tick - row.first_tick) % shield_recheck_frames == 0) set(row, unit);
            next.push_back(row);
            continue;
        }
        session_detail::LandBaseShield row;
        row.object = id;
        row.first_tick = tick;
        set(row, unit);
        next.push_back(row);
    }
    rows = std::move(next);
}

// LBS-07: every AFFECTED_BY_SHIELD unit looks at the battle's shields in object order. A raised dome of a shield hostile to
// it that it touches makes it a crossing unit and ends the look; a lowered hostile shield lets it go from any shield; a
// raised one it does not touch lets it go from that shield. It touches a dome when its distance to the shield is within the
// horizontal half diagonal of its world box of the radius and the segment through it toward the shield centre, its larger
// hard extent each way, meets the dome. Each tick it touches, a crossing unit that is not moving is ordered on 1.25 times
// the half diagonal of its squad's box along its facing. A unit that starts or stops crossing has its speed and damage
// factors read again (LBS-08).
void TacticalSession::Impl::land_shield_crossing_service(std::vector<LiveUnit>& live) {
    auto& rows = land->shield_crossings;
    const auto& content = land->content;
    if (content.shield_affected.empty() || (rows.empty() && land->base_shields.empty())) return;
    const auto members = land->movement.members();
    const auto squads = land->movement.squads();
    const auto member_of = [&](const EntityId id) -> const LandMovingMember* {
        const auto found = std::lower_bound(members.begin(), members.end(), id,
            [](const LandMovingMember& row, const EntityId key) { return row.object < key; });
        return found != members.end() && found->object == id ? &*found : nullptr;
    };
    const auto target_point = [&](const LiveUnit& unit, const CombatProfile* profile) {
        auto point = unit.state.position;
        if (profile && !math::try_add(point.z, profile->ranged_target_z_adjust, point.z)) point.z = unit.state.position.z;
        return point;
    };
    // The point where the unit's segment toward the shield centre meets the raised dome, if it does.
    const auto penetration = [&](const LiveUnit& unit, const LiveUnit& shield) -> std::optional<Vec3> {
        const auto* dome = combat.find(shield.state.type_id);
        if (!dome || !dome->dome || !dome->dome_bounds) return std::nullopt;
        const auto* profile = combat.find(unit.state.type_id);
        const auto from_unit = target_point(unit, profile);
        const auto to_shield = target_point(shield, dome);
        Fixed reach{};
        if (const auto* member = member_of(unit.state.entity_id); member && (member->hard_x > Fixed{} || member->hard_y > Fixed{}))
            reach = std::max(member->hard_x, member->hard_y);
        else if (profile && profile->collision)
            reach = std::max({profile->collision->max.x, Fixed::from_raw(-profile->collision->min.x.raw()),
                profile->collision->max.y, Fixed::from_raw(-profile->collision->min.y.raw())});
        Vec3 delta;
        if (!math::try_subtract(to_shield.x, from_unit.x, delta.x) || !math::try_subtract(to_shield.y, from_unit.y, delta.y)
            || !math::try_subtract(to_shield.z, from_unit.z, delta.z)) return std::nullopt;
        const auto direction = math::normalize(delta);
        if (!direction) return std::nullopt;
        Vec3 from, to;
        for (const auto axis : {&Vec3::x, &Vec3::y, &Vec3::z}) {
            Fixed step;
            if (!math::try_multiply(direction.value().*axis, reach, step) || !math::try_add(from_unit.*axis, step, from.*axis)
                || !math::try_subtract(from_unit.*axis, step, to.*axis)) return std::nullopt;
        }
        const auto placed = session_detail::unit_transform(shield);
        if (!placed) return std::nullopt;
        const auto met = segment_hits_meshes(std::span<const CollisionMesh>(&*dome->dome, 1),
            [](std::size_t) { return true; }, placed.value(), from, to);
        if (!met || !met.value()) return std::nullopt;
        Vec3 contact;
        for (const auto axis : {&Vec3::x, &Vec3::y, &Vec3::z}) {
            Fixed span, part;
            if (!math::try_subtract(to.*axis, from.*axis, span) || !math::try_multiply(span, met.value()->fraction, part)
                || !math::try_add(from.*axis, part, contact.*axis)) return std::nullopt;
        }
        return contact;
    };
    const auto touches = [&](const LiveUnit& unit, const LiveUnit& shield, const Fixed radius) -> std::optional<Vec3> {
        const auto box = world_box(unit, combat.find(unit.state.type_id));
        const auto size = box ? half_diagonal(*box) : std::optional<Fixed>(Fixed{});
        Vec3 delta;
        if (!size || !math::try_subtract(unit.state.position.x, shield.state.position.x, delta.x)
            || !math::try_subtract(unit.state.position.y, shield.state.position.y, delta.y)
            || !math::try_subtract(unit.state.position.z, shield.state.position.z, delta.z)) return std::nullopt;
        const auto distance = math::length(delta);
        Fixed inner, outer;
        if (!distance || !math::try_add(distance.value(), *size, outer) || !math::try_subtract(distance.value(), *size, inner)
            || radius > outer || inner > radius) return std::nullopt;
        return penetration(unit, shield);
    };
    // LBS-08: a crossing unit that is not moving is ordered on along its facing.
    const auto order_on = [&](const LiveUnit& unit) {
        const auto* member = member_of(unit.state.entity_id);
        if (!member || member->squad >= squads.size()) return;
        const auto index = member->squad;
        const auto& squad = squads[index];
        if (member->speed > Fixed{} || squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::yielded
            || squad.order == LandMoveOrder::recovering || land->searches.contains(squad.object)) return;
        std::optional<CollisionBox> bounds;
        for (const auto& row : members) {
            if (row.squad != index) continue;
            const auto* body = session_detail::land_live_unit(std::as_const(live), row.object);
            const auto box = body ? world_box(*body, combat.find(body->state.type_id)) : std::nullopt;
            if (!box) continue;
            if (!bounds) { bounds = box; continue; }
            bounds->min = {std::min(bounds->min.x, box->min.x), std::min(bounds->min.y, box->min.y), std::min(bounds->min.z, box->min.z)};
            bounds->max = {std::max(bounds->max.x, box->max.x), std::max(bounds->max.y, box->max.y), std::max(bounds->max.z, box->max.z)};
        }
        const auto size = bounds ? half_diagonal(*bounds) : std::optional<Fixed>(Fixed{});
        const auto placed = session_detail::unit_transform(unit);
        const auto forward = placed ? math::transform_vector(placed.value(), Vec3{Fixed::from_raw(Fixed::scale), {}, {}})
                                    : core::Result<Vec3>::failure(placed.error());
        Fixed push, x, y;
        math::Vec2 end;
        if (!size || !forward || !math::try_multiply(*size, Fixed::from_raw(Fixed::scale + Fixed::scale / 4), push)
            || !math::try_multiply(forward.value().x, push, x) || !math::try_multiply(forward.value().y, push, y)
            || !math::try_add(unit.state.position.x, x, end.x) || !math::try_add(unit.state.position.y, y, end.y)) return;
        static_cast<void>(session_detail::send_land_squad(*land, live, index, end, completed_tick));
    };
    std::vector<session_detail::LandShieldCrossing> next;
    std::vector<EntityId> changed;
    auto old = rows.begin();
    for (std::size_t slot = 0; slot < live.size(); ++slot) {
        const auto& unit = live[slot];
        const auto id = unit.state.entity_id;
        while (old != rows.end() && old->unit < id) changed.push_back((old++)->unit);
        std::optional<session_detail::LandShieldCrossing> held;
        if (old != rows.end() && old->unit == id) held = *old++;
        if (!content.affected_by_shield(unit.state.type_id) || (unit.durability && unit.durability->hull.raw() <= 0)) {
            if (held) changed.push_back(id);
            continue;
        }
        // A shield that died lets its crossing units go.
        auto current = held && std::any_of(land->base_shields.begin(), land->base_shields.end(),
            [&](const auto& row) { return row.object == held->shield; }) ? held : std::nullopt;
        for (const auto& row : land->base_shields) {
            const auto* shield = session_detail::land_live_unit(std::as_const(live), row.object);
            const auto* type = shield ? content.base_shield(shield->state.type_id) : nullptr;
            if (!type || !players_hostile(snapshot_players, shield->state.owner, unit.state.owner)) continue;
            if (row.state != session_detail::land_shield_up) { current.reset(); continue; }
            const auto contact = touches(unit, *shield, type->radius);
            if (!contact) {
                if (current && current->shield == row.object) current.reset();
                continue;
            }
            current = session_detail::LandShieldCrossing{id, row.object, *contact};
            order_on(live[slot]);
            break;
        }
        if (current) next.push_back(*current);
        if (held.has_value() != current.has_value()) changed.push_back(id);
    }
    while (old != rows.end()) changed.push_back((old++)->unit);
    rows = std::move(next);
    for (const auto id : changed)
        if (auto* unit = session_detail::land_live_unit(live, id)) refresh_land_mode(*unit, live);
    // The damage factor is tick scratch of the gathered units: every crossing unit takes it again each tick.
    for (const auto& row : rows)
        if (auto* unit = session_detail::land_live_unit(live, row.unit)) refresh_damage_modes(*unit);
}

std::vector<TacticalSession::LandShieldCrossingView> TacticalSession::land_shield_crossings() const {
    std::vector<LandShieldCrossingView> result;
    if (!impl_->land) return result;
    for (const auto& row : impl_->land->shield_crossings) result.push_back({row.unit, row.shield, row.contact});
    return result;
}

std::vector<TacticalSession::LandBaseShieldView> TacticalSession::land_base_shields() const {
    std::vector<LandBaseShieldView> result;
    if (!impl_->land) return result;
    for (const auto& row : impl_->land->base_shields) {
        const auto unit = unit_state(row.object);
        if (!unit) continue;
        const auto* type = impl_->land->content.base_shield(unit->type_id);
        if (!type) continue;
        result.push_back({row.object, unit->owner, unit->position, type->radius,
            row.state == session_detail::land_shield_up, row.upgraded});
    }
    return result;
}

// LBS-06 inside a step: the same test against the step's own roster.
bool TacticalSession::Impl::land_base_shield_covers(const std::vector<LiveUnit>& live, const math::Vec3& point) const {
    for (const auto& row : land->base_shields) {
        if (row.state != session_detail::land_shield_up) continue;
        const auto* shield = session_detail::land_live_unit(live, row.object);
        const auto* type = shield ? land->content.base_shield(shield->state.type_id) : nullptr;
        if (type && type->radius.raw() > 0
            && strictly_within_range(shield->state.position, point, type->radius, RangeMetric::spatial)) return true;
    }
    return false;
}

bool TacticalSession::land_base_shield_covers(const math::Vec3& point) const {
    for (const auto& shield : land_base_shields()) {
        if (!shield.up || shield.radius.raw() <= 0) continue;
        if (strictly_within_range(shield.position, point, shield.radius, RangeMetric::spatial)) return true;
    }
    return false;
}

} // namespace eawr::sim::tactical
