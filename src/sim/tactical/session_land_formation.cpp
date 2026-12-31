#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "land_phase_internal.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>

namespace eawr::sim::tactical::session_detail {
namespace {
using math::Fixed;
using math::Vec2;

// The oriented box of a squad (WLPA-95): half the span of its members' slots widened by their hard extents, forward and
// side, plus the container's jiggle for a formation team. A member that authors no hard extent contributes its radius.
struct Extents {
    Fixed forward{}, side{}, spacing{}, radius{};
    bool ok{true};
};
Extents squad_extents(const LandMovement& movement, const std::size_t index) {
    Extents result;
    const auto& squad = movement.squads()[index];
    Vec2 low{}, high{};
    bool first = true;
    for (const auto& member : movement.members()) {
        if (member.squad != index) continue;
        const auto hard_x = member.hard_x > Fixed{} ? member.hard_x : member.profile.radius;
        const auto hard_y = member.hard_y > Fixed{} ? member.hard_y : member.profile.radius;
        Vec2 min, max;
        result.ok &= math::try_subtract(member.slot.x, hard_x, min.x) && math::try_add(member.slot.x, hard_x, max.x)
            && math::try_subtract(member.slot.y, hard_y, min.y) && math::try_add(member.slot.y, hard_y, max.y);
        low = first ? min : Vec2{std::min(low.x, min.x), std::min(low.y, min.y)};
        high = first ? max : Vec2{std::max(high.x, max.x), std::max(high.y, max.y)};
        first = false;
        result.spacing = std::max(result.spacing, member.gap);
        result.radius = std::max(result.radius, member.profile.radius);
    }
    Fixed forward_span, side_span;
    result.ok &= math::try_subtract(high.x, low.x, forward_span) && math::try_subtract(high.y, low.y, side_span);
    result.forward = Fixed::from_raw(forward_span.raw() / 2);
    result.side = Fixed::from_raw(side_span.raw() / 2);
    if (squad.has_formation && !squad.generic_team) {
        result.ok &= math::try_add(result.forward, squad.jiggle, result.forward) && math::try_add(result.side, squad.jiggle, result.side);
    }
    return result;
}

bool bike_or_infantry(const units::LandCollisionGroup group) noexcept {
    return group == units::LandCollisionGroup::infantry || group == units::LandCollisionGroup::bike;
}

// LMF-02: the authored FormationGrouping of a member type (the first company that lists it).
units::LandFormationGrouping grouping_of(const LandSession& land, const TypeId type) {
    for (const auto& company : land.content.companies)
        for (std::size_t i = 0; i < company.members.size() && i < company.company.locomotion.size(); ++i)
            if (company.members[i].type == type) return company.company.locomotion[i].formation_grouping;
    return units::LandFormationGrouping::standard;
}

Vec2 forward_of(const Fixed facing) {
    const auto direction = math::sin_cos_turn(facing);
    return {direction.cosine, direction.sine};
}

std::optional<Fixed> distance_of(const Vec2 a, const Vec2 b) {
    Fixed dx, dy, length;
    if (!math::try_subtract(a.x, b.x, dx) || !math::try_subtract(a.y, b.y, dy) || !math::try_length({dx, dy}, length)) return std::nullopt;
    return length;
}

// WLPA-99 can put a short leg to the start cell's centre before the actual route.
// Skip legs shorter than the formation. If only the final leg remains, keep the plan.
std::optional<Vec2> departure_direction(const LandPath& centre, const std::vector<LandFormationSlot>& slots,
    const LandMovingMember& vehicle) {
    auto low = slots.front().offset, high = low;
    for (const auto& slot : slots) {
        low.x = std::min(low.x, slot.offset.x); high.x = std::max(high.x, slot.offset.x);
        low.y = std::min(low.y, slot.offset.y); high.y = std::max(high.y, slot.offset.y);
    }
    const auto span = [&](Fixed lo, Fixed hi, Fixed hard, Fixed& result) {
        const auto half = hard > Fixed{} ? hard : vehicle.profile.radius;
        Fixed extent;
        return math::try_add(half, half, extent) && math::try_subtract(hi, lo, result) && math::try_add(result, extent, result);
    };
    Fixed depth, width;
    if (!span(low.x, high.x, vehicle.hard_x, depth) || !span(low.y, high.y, vehicle.hard_y, width)) return std::nullopt;
    for (std::size_t i = 1; i + 1 < centre.nodes.size(); ++i) {
        Vec2 leg;
        Fixed length;
        if (!math::try_subtract(centre.nodes[i].x, centre.nodes[i - 1].x, leg.x)
            || !math::try_subtract(centre.nodes[i].y, centre.nodes[i - 1].y, leg.y)
            || !math::try_length(leg, length)) return std::nullopt;
        if (length >= std::max(depth, width)) return leg;
    }
    return std::nullopt;
}

// LMF-06/07: the click can be across a ridge while the departure runs along it. The
// row order is capture-derived. Rank interchangeable vehicles along that stretch.
// The planned rows, final heading and lead stay fixed. Keep the existing assignment
// unless the new one strictly reduces the sum of squared travel to the starting slots.
void match_departure_slots(const LandMovement& movement, const LandPath& centre, std::vector<LandFormationSlot>& slots) {
    if (slots.size() < 2 || centre.nodes.size() < 3) return;
    Vec2 forward{}, side{};
    struct Entry { EntityId id; Vec2 projection; };
    std::vector<Entry> rows;
    rows.reserve(slots.size());
    const auto squads = movement.squads();
    const auto members = movement.members();
    const LandMovingMember* first = nullptr;
    for (const auto& slot : slots) {
        const auto squad = std::find_if(squads.begin(), squads.end(), [&](const auto& s) { return s.object == slot.id; });
        if (squad == squads.end() || squad->generic_team) return;
        const auto index = static_cast<std::size_t>(squad - squads.begin());
        const LandMovingMember* vehicle = nullptr;
        for (const auto& member : members) if (member.squad == index) {
            if (vehicle) return;
            vehicle = &member;
        }
        if (!vehicle || vehicle->source.type.empty() || vehicle->source.named_hero || vehicle->source.generic_hero) return;
        const auto group = vehicle->profile.collision_class;
        if (group != units::LandCollisionGroup::vehicle && group != units::LandCollisionGroup::large_vehicle) return;
        if (!first) {
            first = vehicle;
            const auto leg = departure_direction(centre, slots, *first);
            if (!leg || !math::try_subtract(Fixed{}, leg->y, side.x)) return;
            forward = *leg;
            side.y = forward.x;
        }
        if (vehicle->source.type != first->source.type || group != first->profile.collision_class
            || vehicle->hard_x != first->hard_x || vehicle->hard_y != first->hard_y || vehicle->profile.radius != first->profile.radius) return;
        Vec2 delta, projection;
        if (!math::try_subtract(squad->position.x, centre.nodes.front().x, delta.x)
            || !math::try_subtract(squad->position.y, centre.nodes.front().y, delta.y)
            || !math::try_dot(delta, forward, projection.x) || !math::try_dot(delta, side, projection.y)) return;
        rows.push_back({slot.id, projection});
    }
    // Both assignments have the same sums of squared lengths. Only the cross term
    // changes, and both projections use the same positive scale (the departure leg length).
    const auto score = [&]() -> std::optional<Fixed> {
        Fixed total{};
        for (std::size_t i = 0; i < slots.size(); ++i) {
            Fixed term;
            if (!math::try_dot(rows[i].projection, slots[i].offset, term) || !math::try_add(total, term, total)) return std::nullopt;
        }
        return total;
    };
    const auto before = score();
    std::sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) {
        return a.projection.x != b.projection.x ? a.projection.x > b.projection.x : a.id < b.id;
    });
    for (std::size_t i = 0; i < slots.size();) {
        auto end = i + 1;
        while (end < slots.size() && slots[end].offset.x == slots[i].offset.x) ++end;
        std::sort(rows.begin() + static_cast<std::ptrdiff_t>(i), rows.begin() + static_cast<std::ptrdiff_t>(end),
            [](const Entry& a, const Entry& b) {
                return a.projection.y != b.projection.y ? a.projection.y < b.projection.y : a.id < b.id;
            });
        i = end;
    }
    const auto after = score();
    if (before && after && *after > *before)
        for (std::size_t i = 0; i < slots.size(); ++i) slots[i].id = rows[i].id;
}

// Where a member of a formation ends: its slot, the disc round its box and the end of its route.
struct MemberEnd {
    Vec2 slot{}, at{};
    Fixed radius{};
};
// The room two members need between their ends: both discs, but no more than the plan gave them. One unit less is still enough.
std::optional<Fixed> room_between(const MemberEnd& a, const MemberEnd& b) {
    const auto planned = distance_of(a.slot, b.slot);
    Fixed discs, room;
    if (!planned || !math::try_add(a.radius, b.radius, discs)
        || !math::try_subtract(std::min(discs, *planned), Fixed::from_raw(Fixed::scale), room)) return std::nullopt;
    return room;
}
bool too_close(const MemberEnd& a, const MemberEnd& b) {
    const auto room = room_between(a, b), actual = distance_of(a.at, b.at);
    return room && actual && *actual < *room;
}

// Rejects a place that another member ends on, and one the member cannot step to from its last two nodes.
struct FreeEnd final : LandPlacementFilter {
    const LandOccupancy& occupancy;
    const LandPathRequest& request;
    const std::vector<MemberEnd>& taken;
    MemberEnd self;
    Vec2 before{}, last{};
    FreeEnd(const LandOccupancy& ground, const LandPathRequest& mover, const std::vector<MemberEnd>& others, const MemberEnd& own,
        const Vec2 previous) : occupancy(ground), request(mover), taken(others), self(own), before(previous), last(own.at) {}
    [[nodiscard]] bool steps_from(const Vec2 from, const Vec2 at) const {
        return from != at && land_segment_admitted(occupancy, from, at, request.radius, request.mask, request.occupation_width);
    }
    [[nodiscard]] bool rejects(const Vec2 at) const override {
        auto moved = self;
        moved.at = at;
        return std::any_of(taken.begin(), taken.end(), [&](const auto& other) { return too_close(moved, other); })
            || (!steps_from(before, at) && !steps_from(last, at));
    }
};

// A member whose slot lies on closed ground is narrowed towards the shared centre path (land_formation_member_path), and several
// members of one order can be narrowed onto the same point. They then hold each other off it until they give up. Such a member
// ends at the nearest free place it can step to instead, of two equally near ones at that on the side of the click. Without one the
// route stays as it is.
void separate_end(const LandOccupancy& occupancy, const LandPathRequest& request, const std::vector<MemberEnd>& taken, MemberEnd& self,
    const Vec2 click, std::vector<Vec2>& nodes, std::vector<std::uint32_t>& segments) {
    self.at = nodes.back();
    if (std::none_of(taken.begin(), taken.end(), [&](const auto& other) { return too_close(self, other); })) return;
    const FreeEnd filter(occupancy, request, taken, self, nodes[nodes.size() - 2]);
    LandPlacementQuery query;
    query.mask = request.mask; query.from = click; query.desired = self.at; query.radius = self.radius;
    query.occupation_width = request.occupation_width; query.footprint = request.radius; query.filter = &filter;
    const auto place = land_find_open_position(occupancy, query);
    if (place.status != LandPlacementStatus::adjusted) return;
    if (filter.steps_from(filter.before, place.position)) nodes.back() = place.position;
    else {
        nodes.push_back(place.position);
        segments.push_back(segments.back());
    }
    self.at = place.position;
}
} // namespace

// LBS-10: compare the endpoints against each reduced dome separately.
bool land_attack_shield_between(const LandSession& land, const std::vector<LiveUnit>& live,
    const std::span<const SnapshotPlayer> players, const PlayerId owner, const CombatProfile* guns,
    const Fixed margin, const math::Vec3 from, const math::Vec3 to) {
    const bool damages = guns && std::any_of(guns->weapons.begin(), guns->weapons.end(),
        [](const auto& weapon) { return weapon.shot && weapon.shot->shield_damage; });
    for (const auto& row : land.base_shields) {
        if (row.state != land_shield_up || (!row.upgraded && !damages)) continue;
        const auto* shield = land_live_unit(live, row.object);
        if (!shield || players_allied(players, owner, shield->state.owner)) continue;
        const auto* type = land.content.base_shield(shield->state.type_id);
        Fixed radius;
        if (!type || type->radius <= margin || !math::try_subtract(type->radius, margin, radius)) continue;
        const auto inside = [&](math::Vec3 point) {
            return strictly_within_range(shield->state.position, point, radius, RangeMetric::spatial);
        };
        if (inside(from) != inside(to)) return true;
    }
    return false;
}

std::optional<std::vector<LandFormationPlan>> plan_land_group_move(const LandSession& land, const std::span<const EntityId> squads,
    const Vec2 click, const std::map<EntityId, Fixed>& ranges, const std::uint32_t minimum_width,
    const std::optional<LandAttackLayout> attack) {
    const auto all = land.movement.squads();
    const auto members = land.movement.members();
    const auto& settings = land.content.formation;
    if (!settings.authored || squads.empty()) return std::nullopt;
    // The target contributes its radius, never a second, padded obstacle.
    // An order may name the squad or one of its members.
    const auto target_member = attack ? std::find_if(members.begin(), members.end(),
        [&](const auto& member) { return member.object == attack->target; }) : members.end();
    std::vector<LandFormationObject> objects;
    std::vector<LandFormationObstacle> obstacles;
    for (std::size_t index = 0; index < all.size(); ++index) {
        const auto& squad = all[index];
        const auto leader = std::find_if(members.begin(), members.end(), [index](const auto& row) { return row.squad == index; });
        if (leader == members.end()) continue;
        const auto extents = squad_extents(land.movement, index);
        if (!extents.ok) return std::nullopt;
        const bool team = squad.has_formation && !squad.generic_team;
        const auto group = team ? squad.collision_class : leader->profile.collision_class;
        const bool listed = std::find(squads.begin(), squads.end(), squad.object) != squads.end();
        // A stopped vehicle may trail its path anchor. On the targeting arc its physical
        // box determines both the approach bearing and the room left for its neighbours.
        const bool stationary = attack && !team && !squad.generic_team && land.movement.single_body(index)
            && squad.speed == Fixed{} && leader->speed == Fixed{};
        if (listed) {
            const auto request = land.requests.find(squad.object);
            if (request == land.requests.end()) return std::nullopt;
            LandFormationObject object;
            object.id = squad.object;
            object.position = stationary && squads.size() == 1 ? leader->position : squad.position;
            object.half_forward = extents.forward; object.half_side = extents.side;
            object.radius = std::max(extents.radius, request->second.radius); object.spacing = extents.spacing;
            if (team) {
                const auto root = land.bindings.find(squad.object);
                if (root == land.bindings.end()) return std::nullopt;
                const auto company = std::find_if(land.content.companies.begin(), land.content.companies.end(),
                    [&](const auto& item) { return item.type == root->second.first; });
                if (company == land.content.companies.end()
                    || !math::try_multiply(company->company.team_formation_spacing.value_or(Fixed{}),
                        Fixed::from_raw(land_formation_spacing_scale * Fixed::scale), object.spacing)) return std::nullopt;
            }
            object.speed = squad.speed_limit(); object.mask = request->second.mask;
            object.occupation_width = std::max(request->second.occupation_width, minimum_width);
            const auto range = ranges.find(squad.object);
            object.range = range != ranges.end() ? range->second : Fixed{};
            object.infantry_class = bike_or_infantry(group); object.giant = group == units::LandCollisionGroup::giant_vehicle;
            object.formation_team = team;
            bool hero = false;
            for (const auto& member : members) if (member.squad == index) hero = hero || member.source.named_hero || member.source.generic_hero;
            object.hero = hero;
            const auto binding = land.bindings.find(leader->object);
            if (binding != land.bindings.end()) object.type = binding->second.first;
            object.grouping = binding != land.bindings.end() ? grouping_of(land, binding->second.first) : units::LandFormationGrouping::standard;
            // LMF-02: a team container recruits by the longer distance; so does anything that is not plain infantry
            // (a bike is not).
            object.recruit = (!team && group == units::LandCollisionGroup::infantry) ? settings.infantry_recruit : settings.vehicle_recruit;
            objects.push_back(object);
        } else if (group != units::LandCollisionGroup::none) {
            if (attack && (squad.object == attack->target
                || (target_member != members.end() && target_member->squad == index))) continue;
            // LMF-05: a body outside the order stands where its walk ends.
            LandFormationObstacle obstacle;
            const bool walking = squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering;
            obstacle.position = walking && !squad.path.nodes.empty() ? squad.path.nodes.back()
                : stationary ? leader->position : squad.position;
            obstacle.axis = forward_of(stationary && !walking ? leader->facing : squad.facing);
            if (attack && attack->places) {
                const auto place = attack->places->find(squad.object);
                if (place != attack->places->end()) {
                    obstacle.position = place->second.destination;
                    obstacle.axis = place->second.heading;
                }
            }
            obstacle.half_forward = extents.forward; obstacle.half_side = extents.side;
            obstacle.infantry_class = bike_or_infantry(group); obstacle.formation_team = team;
            obstacles.push_back(obstacle);
        }
    }
    // WLPA-66 / LMF-05: only occupied build pads have bodies; empty pads remain open.
    for (const auto& pad : land.movement.pads()) {
        if (attack && pad.object == attack->target) continue;
        LandFormationObstacle obstacle;
        obstacle.position = pad.position; obstacle.axis = forward_of(pad.facing);
        obstacle.half_forward = pad.half_x; obstacle.half_side = pad.half_y;
        obstacles.push_back(obstacle);
    }
    if (objects.size() != squads.size()) return std::nullopt;
    return land_plan_formations(land.occupancy, settings, objects, obstacles, click, nullptr,
        attack ? std::optional{attack->radius} : std::nullopt);
}

void begin_land_attack_formations(LandSession& land, std::map<EntityId, LandAttackApproach>& approaches) {
    // Two orders can name the same target in the same tick. The accepted command, not the
    // target, determines who moves together. Replacements have already released old routes.
    std::map<std::size_t, std::vector<EntityId>> groups;
    for (const auto& [id, entry] : approaches)
        if (entry.distance > Fixed{}) groups[entry.command].push_back(id);
    for (const auto& group : groups) {
        const auto& ids = group.second;
        if (ids.size() < 2) continue;
        const auto& first = approaches.at(ids.front());
        std::map<EntityId, Fixed> ranges;
        for (const auto id : ids) ranges.emplace(id, approaches.at(id).distance);
        const auto plans = plan_land_group_move(land, ids, first.target, ranges, 0, LandAttackLayout{first.radius, first.target_id});
        if (!plans) continue;
        for (const auto& plan : *plans) {
            LandFormationOrder order;
            order.lead = plan.lead;
            order.heading = plan.heading;
            order.slots = plan.slots;
            auto& centre = order.request;
            centre = land.requests.at(plan.lead);
            centre.start = plan.start;
            centre.end = plan.destination;
            centre.mask = plan.mask;
            centre.radius = std::max(centre.radius, plan.radius);
            centre.width = std::max(centre.width, plan.width);
            for (const auto& slot : plan.slots) {
                auto& entry = approaches.at(slot.id);
                auto& request = land.requests.at(slot.id);
                request.start = land.movement.squads()[entry.squad].position;
                request.end = land_formation_slot_position(centre.end, plan.heading, slot.offset).value_or(centre.end);
                static_cast<void>(land.movement.set_formation(entry.squad, plan.lead, slot.offset));
                entry.grouped = true;
            }
            land.searches.emplace(plan.lead, LandPathService::begin(land.occupancy, land.arena, centre));
            land.formations.emplace(plan.lead, std::move(order));
        }
    }
}

void begin_land_member_search(LandSession& land, const EntityId squad, const LandFormationOrder& order, const Vec2 slot) {
    const auto all = land.movement.squads();
    const auto at = std::find_if(all.begin(), all.end(), [squad](const auto& row) { return row.object == squad; });
    const auto base = land.requests.find(squad);
    if (at == all.end() || base == land.requests.end()) return;
    auto request = base->second;
    request.start = at->position;
    LandPlacementQuery query;
    query.mask = request.mask; query.from = request.start;
    query.radius = land.movement.hard_radius(static_cast<std::size_t>(at - all.begin())).value_or(request.radius);
    query.occupation_width = request.occupation_width; query.footprint = request.radius; query.facing = at->facing;
    query.desired = land_formation_slot_position(order.request.end, order.heading, slot).value_or(order.request.end);
    const auto placement = land_find_open_position(land.occupancy, query);
    request.end = placement.status == LandPlacementStatus::none ? order.request.end : placement.position;
    base->second = request;
    land.searches.erase(squad);
    land.searches.emplace(squad, LandPathService::begin(land.occupancy, land.arena, request));
}

void release_land_formation_member(LandSession& land, const EntityId squad, const std::span<const EntityId> keep,
    const std::span<const EntityId> renewed) {
    for (auto formation = land.walking_formations.begin(); formation != land.walking_formations.end();) {
        auto& slots = formation->second.slots;
        std::erase_if(slots, [squad](const auto& member) { return member.slot.id == squad; });
        if (slots.empty()) formation = land.walking_formations.erase(formation);
        else if (formation->first == squad) {
            // A departed lead must not collide with a new formation it may later lead.
            auto retained = std::move(formation->second);
            formation = land.walking_formations.erase(formation);
            const auto new_lead = retained.slots.front().slot.id;
            for (const auto& entry : retained.slots) {
                const auto& slot = entry.slot;
                const auto squads = land.movement.squads();
                const auto member = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == slot.id; });
                if (member != squads.end()) static_cast<void>(land.movement.set_formation(
                    static_cast<std::size_t>(member - squads.begin()), new_lead, slot.offset));
            }
            land.walking_formations.emplace(new_lead, std::move(retained));
        }
        else ++formation;
    }
    for (auto order = land.formations.begin(); order != land.formations.end();) {
        if (std::find(keep.begin(), keep.end(), order->first) != keep.end()) { ++order; continue; }
        auto& slots = order->second.slots;
        const auto slot = std::find_if(slots.begin(), slots.end(), [squad](const auto& row) { return row.id == squad; });
        if (slot == slots.end()) { ++order; continue; }
        if (order->first != squad) {
            slots.erase(slot);
            ++order;
            continue;
        }
        // The lead's search carries the centre path: it goes, and the others search alone.
        const auto released = std::move(order->second);
        land.searches.erase(order->first);
        order = land.formations.erase(order);
        for (const auto& other : released.slots) {
            if (other.id == squad || std::find(renewed.begin(), renewed.end(), other.id) != renewed.end()) continue;
            // They search alone now: none of them names the lead any more.
            const auto all = land.movement.squads();
            const auto member = std::find_if(all.begin(), all.end(), [&](const auto& row) { return row.object == other.id; });
            if (member != all.end()) static_cast<void>(land.movement.set_formation(static_cast<std::size_t>(member - all.begin()), 0, {}));
            begin_land_member_search(land, other.id, released, other.offset);
        }
    }
}

std::vector<std::pair<EntityId, Vec2>> install_land_formation(LandSession& land, const LandFormationOrder& order,
    const LandPath& centre, const Vec2 click, const std::uint64_t tick) {
    std::vector<std::pair<EntityId, Vec2>> alone;
    LandWalkingFormation walking;
    walking.centre = centre;
    std::vector<MemberEnd> ends;
    auto slots = order.slots;
    match_departure_slots(land.movement, centre, slots);
    for (const auto& slot : slots) {
        const auto all = land.movement.squads();
        const auto at = std::find_if(all.begin(), all.end(), [&](const auto& row) { return row.object == slot.id; });
        const auto request = land.requests.find(slot.id);
        if (at == all.end() || request == land.requests.end()) continue; // the squad died while the path was searched
        const auto index = static_cast<std::size_t>(at - all.begin());
        // The slot's own route first; when it cannot be built or installed (a corner or a wall tip next to the route), the
        // route at the slot's side offset only, then along the centre path itself. The member then ends near its slot, not
        // on it, instead of searching alone for a long time.
        const Vec2 variants[3] = {slot.offset, Vec2{Fixed{}, slot.offset.y}, Vec2{}};
        bool installed = false;
        std::vector<std::uint32_t> correspondence;
        MemberEnd end;
        end.slot = slot.offset;
        if (const auto extents = squad_extents(land.movement, index);
            !extents.ok || !math::try_length({extents.forward, extents.side}, end.radius)) end.radius = {};
        for (const auto& variant : variants) {
            auto nodes = land_formation_member_path(land.occupancy, centre.nodes, at->position, variant, request->second.mask,
                request->second.radius, order.heading, &correspondence, request->second.occupation_width);
            if (!nodes) continue;
            separate_end(land.occupancy, request->second, ends, end, click, *nodes, correspondence);
            LandPath path;
            path.status = LandPathStatus::found; path.nodes = *nodes;
            bool measured = true;
            for (std::size_t i = 1; i < nodes->size() && measured; ++i) {
                Fixed dx, dy, segment;
                measured = math::try_subtract((*nodes)[i].x, (*nodes)[i - 1].x, dx) && math::try_subtract((*nodes)[i].y, (*nodes)[i - 1].y, dy)
                    && math::try_length({dx, dy}, segment) && math::try_add(path.length, segment, path.length);
            }
            if (measured && land.movement.install_path(index, std::move(path), tick)) { installed = true; break; }
        }
        if (!installed) {
            static_cast<void>(land.movement.set_formation(index, 0, {}));
            alone.emplace_back(slot.id, slot.offset);
        }
        else {
            ends.push_back(end);
            walking.slots.push_back({slot, std::move(correspondence), 0});
        }
    }
    std::sort(walking.slots.begin(), walking.slots.end(), [](const auto& a, const auto& b) { return a.slot.id < b.slot.id; });
    if (!walking.slots.empty()) {
        const auto lead_kept = std::any_of(walking.slots.begin(), walking.slots.end(),
            [&](const auto& entry) { return entry.slot.id == order.lead; });
        const auto retained_lead = lead_kept ? order.lead : walking.slots.front().slot.id;
        if (!lead_kept || slots != order.slots) for (const auto& entry : walking.slots) {
            const auto squads = land.movement.squads();
            const auto member = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == entry.slot.id; });
            if (member != squads.end()) static_cast<void>(land.movement.set_formation(
                static_cast<std::size_t>(member - squads.begin()), retained_lead, entry.slot.offset));
        }
        land.walking_formations[retained_lead] = std::move(walking);
    }
    return alone;
}

core::Result<void> prepare_land_formation_speeds(LandSession& land, const PartitionExecutor& executor) {
    if (land.walking_formations.empty()) {
        land.formation_speeds.clear();
        return core::Result<void>::success();
    }
    auto squads = land.movement.squads();
    land.formation_finished.clear();
    land.formation_work.clear();
    for (auto& [lead, formation] : land.walking_formations) {
        static_cast<void>(lead);
        land.formation_work.push_back(&formation);
    }
    land.formation_scratch.resize(land.formation_work.size());
    struct Context { LandSession& land; std::span<const LandMovingSquad> squads; } context{land, squads};
    const auto lifecycle = land_phase(executor, "land-formation-lifecycle", tick_partition_count, [&context](std::size_t partition) {
        const auto range = partition_range(partition, context.land.formation_work.size());
        for (auto f = range.begin; f < range.end; ++f) {
            auto& finished = context.land.formation_scratch[f].finished;
            finished.clear();
            for (const auto& member : context.land.formation_work[f]->slots) {
                const auto at = std::find_if(context.squads.begin(), context.squads.end(),
                    [&](const auto& row) { return row.object == member.slot.id; });
                if (at == context.squads.end() || at->order == LandMoveOrder::reached || at->order == LandMoveOrder::dropped
                    || at->order == LandMoveOrder::idle) { finished.push_back(member.slot.id); continue; }
                // A member whose own path no longer is the route built along the shared one (a contact or another order
                // replaced it) is out of the formation: its speed is no longer coupled to the others.
                if (member.centre_segments.empty() || member.centre_segments.size() != at->path.nodes.size())
                    finished.push_back(member.slot.id);
            }
        }
    });
    if (!lifecycle) return lifecycle;
    for (const auto& scratch : land.formation_scratch)
        land.formation_finished.insert(land.formation_finished.end(), scratch.finished.begin(), scratch.finished.end());
    // Only completed memberships are committed serially, in formation and slot order.
    const auto release_finished = [&] {
        for (const auto id : land.formation_finished) {
            release_land_formation_member(land, id);
            squads = land.movement.squads();
            const auto at = std::find_if(squads.begin(), squads.end(), [id](const auto& row) { return row.object == id; });
            if (at != squads.end()) static_cast<void>(land.movement.set_formation(static_cast<std::size_t>(at - squads.begin()), 0, {}));
        }
    };
    release_finished();
    squads = land.movement.squads();
    land.formation_speeds.assign(squads.size(), std::nullopt);
    land.formation_work.clear();
    if (!land.content.formation.speed_authored) return core::Result<void>::success();
    for (auto& [lead, formation] : land.walking_formations) {
        static_cast<void>(lead);
        land.formation_work.push_back(&formation);
    }
    land.formation_scratch.resize(land.formation_work.size());
    context.squads = squads;
    const auto phase = land_phase(executor, "land-formation-speed", tick_partition_count, [&context](std::size_t partition) {
        const auto range = partition_range(partition, context.land.formation_work.size());
        for (auto f = range.begin; f < range.end; ++f) {
            const auto& formation = *context.land.formation_work[f];
            auto& scratch = context.land.formation_scratch[f];
            scratch.valid = true; scratch.indices.clear(); scratch.deviations.clear(); scratch.segments.clear(); scratch.speeds.clear();
            for (const auto& member : formation.slots) {
                const auto at = std::find_if(context.squads.begin(), context.squads.end(),
                    [&](const auto& row) { return row.object == member.slot.id; });
                if (at == context.squads.end() || member.centre_segments.empty()
                    || member.centre_segments.size() != at->path.nodes.size()) {
                    scratch.valid = false; break;
                }
                scratch.indices.push_back(static_cast<std::size_t>(at - context.squads.begin()));
                const auto limit = member.centre_segments[std::min(at->next_node, member.centre_segments.size() - 1)];
                const auto segment = land_formation_advance_segment(formation.centre.nodes, member.current_segment,
                    std::max(member.current_segment, limit), at->position);
                if (!segment) { scratch.valid = false; break; }
                scratch.segments.push_back(*segment);
            }
            if (!scratch.valid || scratch.indices.empty()) continue;
            Fixed maximum{}, minimum{}, common = context.squads[scratch.indices.front()].speed_limit();
            for (const auto index : scratch.indices) common = std::min(common, context.squads[index].speed_limit());
            for (std::size_t i = 0; i < scratch.indices.size(); ++i) {
                const auto& member = formation.slots[i];
                const auto& squad = context.squads[scratch.indices[i]];
                bool collision_slow = false;
                for (const auto& contact : context.land.movement.contacts()) {
                    if (contact.kind != LandContactKind::moving_moving) continue;
                    // LMF-09: the body causing a moving-pair slowdown keeps zero deviance. A published limit at or above
                    // the peer's maximum does not slow it. Pair-sweep holds are reflected in its committed collision speed.
                    const auto slowed = [&](EntityId id, const std::optional<Fixed>& limit) {
                        const auto peer = std::find_if(context.squads.begin(), context.squads.end(),
                            [id](const auto& row) { return row.object == id; });
                        return peer != context.squads.end() && ((limit && *limit < peer->speed_limit())
                            || peer->collision_speed < peer->assigned_speed);
                    };
                    collision_slow = collision_slow || (contact.first == squad.object && slowed(contact.second, contact.second_speed_limit))
                        || (contact.second == squad.object && slowed(contact.first, contact.first_speed_limit));
                }
                scratch.observations.clear();
                if (!collision_slow) for (std::size_t j = 0; j < scratch.indices.size(); ++j) {
                    if (i == j) continue;
                    const auto& other = context.squads[scratch.indices[j]];
                    const auto& other_member = formation.slots[j];
                    const auto segment_i = scratch.segments[i];
                    const auto segment_j = scratch.segments[j];
                    const auto distance = land_formation_forward_offset(formation.centre.nodes, segment_i, squad.position, segment_j, other.position);
                    Fixed dx;
                    if (!distance || !math::try_subtract(other_member.slot.offset.x, member.slot.offset.x, dx)) {
                        scratch.valid = false; break;
                    }
                    scratch.observations.push_back({dx, *distance});
                }
                if (!scratch.valid) break;
                const auto deviance = land_formation_deviance(scratch.observations);
                if (!deviance) { scratch.valid = false; break; }
                scratch.deviations.push_back(*deviance);
                maximum = std::max(maximum, *deviance); minimum = std::min(minimum, *deviance);
            }
            if (!scratch.valid) continue;
            for (std::size_t i = 0; i < scratch.indices.size(); ++i) {
                const auto index = scratch.indices[i];
                const auto cap = land_formation_speed(scratch.deviations[i], maximum, minimum, common,
                    context.squads[index].speed_limit(), context.land.movement.formation_deceleration(index));
                if (!cap) { scratch.valid = false; break; }
                scratch.speeds.emplace_back(index, *cap);
            }
        }
    });
    if (!phase) return phase;
    // Remake guard (#6504): a formation whose speeds cannot be computed is dissolved and its members walk on at their own
    // speed. It does not fail the tick, and the other formations keep theirs.
    land.formation_finished.clear();
    for (std::size_t f = 0; f < land.formation_scratch.size(); ++f) {
        const auto& scratch = land.formation_scratch[f];
        if (!scratch.valid) {
            for (const auto& member : land.formation_work[f]->slots) land.formation_finished.push_back(member.slot.id);
            continue;
        }
        for (std::size_t i = 0; i < scratch.segments.size(); ++i)
            land.formation_work[f]->slots[i].current_segment = scratch.segments[i];
        for (const auto& [index, speed] : scratch.speeds) land.formation_speeds[index] = speed;
    }
    release_finished();
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical::session_detail
