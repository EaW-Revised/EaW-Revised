#include "combat_algorithms.hpp"
#include "entity_lookup.hpp"
#include "orders_internal.hpp"
#include "rocket_internal.hpp"

#include <cassert>
#include <limits>

namespace eawr::sim::tactical {
using detail::combat_detail::one_raw;

bool players_allied(const std::span<const SnapshotPlayer> players, const PlayerId owner, const PlayerId target) noexcept {
    const auto find = [&](const PlayerId id) -> const SnapshotPlayer* {
        const auto entry = std::lower_bound(players.begin(), players.end(), id,
            [](const SnapshotPlayer& player, const PlayerId value) { return player.player_id < value; });
        return entry != players.end() && entry->player_id == id ? &*entry : nullptr;
    };
    const auto* source = find(owner);
    const auto* recipient = find(target);
    // WPR-33/WHZ-51: neutral relationships are bound faction data, never an alliance
    // inferred solely from a matching numeric team (including the neutral team).
    return source != nullptr && recipient != nullptr && (owner == target
        || (!source->neutral && !recipient->neutral && source->team_id == recipient->team_id));
}

bool players_hostile(const std::span<const SnapshotPlayer> players, const PlayerId owner, const PlayerId target) noexcept {
    if (owner == target) return false;
    const auto find = [&](const PlayerId id) -> const SnapshotPlayer* {
        if (players.size() <= 8) {
            for (const auto& player : players) {
                if (player.player_id == id) return &player;
            }
            return nullptr;
        }
        const auto entry = std::lower_bound(players.begin(), players.end(), id,
            [](const SnapshotPlayer& player, const PlayerId value) { return player.player_id < value; });
        return entry != players.end() && entry->player_id == id ? &*entry : nullptr;
    };
    const auto* source = find(owner);
    const auto* recipient = find(target);
    return source != nullptr && recipient != nullptr && !source->neutral && !recipient->neutral
        && source->team_id != recipient->team_id;
}
OpportunityOutcome service_opportunity(
    const std::uint64_t frame, const OpportunityGates& gates, OpportunityState& state, OpportunityWorld& world) {
    OpportunityOutcome outcome;
    if (!gates.admitted) {
        return outcome; // R-01: no work, the reference stays
    }
    bool just_cleared = false;
    if (state.target != invalid_entity_id) {
        if (world.attempt(state.target, true)) {
            outcome.fired = true; // R-02: kept, no scan, no event
            return outcome;
        }
        state.target = invalid_entity_id; // R-03
        just_cleared = true;
    }
    // R-04: strictly more than trunc(fps * 0.5) frames since the last scan.
    const auto interval = static_cast<std::uint64_t>(gates.logical_fps / 2U);
    const bool due = frame >= state.last_scan_frame && frame - state.last_scan_frame > interval;
    if (!just_cleared && !due) {
        return outcome;
    }
    state.last_scan_frame = frame;
    if (gates.parent_suppressed) {
        return outcome; // R-05: before the player-start draw
    }
    const auto count = world.player_count();
    if (count == 0) {
        return outcome;
    }
    auto index = static_cast<std::size_t>(world.draw_player_start(static_cast<std::uint32_t>(count)));
    outcome.player_start_draws = 1;
    EntityId best = invalid_entity_id;
    math::Fixed best_priority{};
    bool terminal = false;
    for (std::size_t visit = 0; visit < count && !terminal; ++visit) {
        const auto relation = world.relation(index);
        // R-05, R-06: an absent slot and a nebula-fogged player spend the visit without advancing.
        if (relation == PlayerRelation::absent || world.nebula_fogged(index)) {
            continue;
        }
        if (relation == PlayerRelation::hostile) {
            for (const auto id : world.candidates(index)) {
                const auto candidate = world.candidate(id);
                // R-08: suitability, then the turret's pointing test, then the rest, then priority.
                if (!candidate.suitable || !candidate.pointable || !candidate.eligible || !candidate.priority) {
                    continue;
                }
                // R-09: lower wins, a tie keeps the first.
                if (best != invalid_entity_id && !(*candidate.priority < best_priority)) {
                    continue;
                }
                if (!world.aim_acceptable(candidate) || candidate.opportunity_fire_disabled) {
                    continue;
                }
                best = candidate.id;
                best_priority = *candidate.priority;
                if (best_priority.raw() == one_raw) {
                    terminal = true;
                    break;
                }
            }
        }
        index = (index + 1U) % count;
    }
    if (best == invalid_entity_id) {
        return outcome; // R-14
    }
    // R-12: tried at once; an event only when that attempt succeeds.
    state.target = best;
    if (world.attempt(best, false)) {
        outcome.fired = true;
        outcome.acquired = true;
    } else {
        state.target = invalid_entity_id;
    }
    return outcome;
}


namespace detail {
using namespace combat_detail;

namespace {

// WWP-21: a type's soft radius outside a formation: its loaded combat geometry, else its
// movement footprint, else the larger planar half extent of its collision box.
[[nodiscard]] math::Fixed type_radius(const TargetFootprint* geometry, const MotionTable* motion, const TypeId type_id,
    const CombatProfile* profile) noexcept {
    if (geometry != nullptr) return geometry->radius;
    if (const auto* footprint = motion != nullptr ? motion->footprint(type_id) : nullptr) return footprint->radius;
    if (profile == nullptr || !profile->collision) return {};
    const auto& box = *profile->collision;
    return math::Fixed::from_raw(std::max(box.max.x.raw() - box.min.x.raw(), box.max.y.raw() - box.min.y.raw()) / 2);
}

// WWP-21: the ideal team box over `count` roster slots; `extents(slot)` gives a live member's
// planar hard half extents, or nothing for a slot without a member.
template <typename Extents>
[[nodiscard]] core::Result<TargetFootprint> ideal_team_footprint(const std::size_t count, const SquadronProfile& profile,
    Extents&& extents) {
    motion_detail::Calc calc;
    math::Fixed low_x{}, low_y{}, high_x{}, high_y{};
    // WWP-21: the ideal team box includes the origin and live members' compacted base slots,
    // widened by each member's hard extents. Actual scattered flight positions do not enter it.
    for (std::size_t slot = 0; slot < count; ++slot) {
        const std::optional<std::pair<math::Fixed, math::Fixed>> half = extents(slot, calc);
        if (!half) continue;
        const auto offset = slot < profile.offsets.size() ? profile.offsets[slot] : math::Vec3{};
        const auto [x, y] = *half;
        low_x = std::min(low_x, calc.sub(offset.x, x));
        high_x = std::max(high_x, calc.add(offset.x, x));
        low_y = std::min(low_y, calc.sub(offset.y, y));
        high_y = std::max(high_y, calc.add(offset.y, y));
    }
    const auto x = math::Fixed::from_raw(calc.sub(high_x, low_x).raw() / 2);
    const auto y = math::Fixed::from_raw(calc.sub(high_y, low_y).raw() / 2);
    const auto radius = calc.length(x, y);
    if (!calc.ok()) return core::Result<TargetFootprint>::failure(calc.error("team target footprint"));
    return core::Result<TargetFootprint>::success({profile.type_id, radius, x, y});
}

// A member's planar hard half extents from its combat geometry, else its movement footprint,
// else half its collision box.
[[nodiscard]] std::pair<math::Fixed, math::Fixed> member_extents(const TargetFootprint* geometry,
    const MotionTable* motion, const TypeId type_id, const CombatProfile* profile, motion_detail::Calc& calc) {
    const auto* movement = motion != nullptr ? motion->footprint(type_id) : nullptr;
    auto x = geometry != nullptr ? geometry->x_extent : movement != nullptr ? movement->x_extent : math::Fixed{};
    auto y = geometry != nullptr ? geometry->y_extent : movement != nullptr ? movement->y_extent : math::Fixed{};
    if (geometry == nullptr && movement == nullptr && profile != nullptr && profile->collision) {
        const auto& box = *profile->collision;
        x = math::Fixed::from_raw(calc.sub(box.max.x, box.min.x).raw() / 2);
        y = math::Fixed::from_raw(calc.sub(box.max.y, box.min.y).raw() / 2);
    }
    return {x, y};
}

} // namespace

std::pair<math::Fixed, math::Fixed> targeting_extents(const TargetFootprint& footprint, const bool deployed) noexcept {
    const auto bow = footprint.bow_extent.value_or(footprint.x_extent), beam = footprint.beam_extent.value_or(footprint.y_extent);
    if (!deployed) return {bow, beam};
    return {footprint.deployed_bow_extent.value_or(bow), footprint.deployed_beam_extent.value_or(beam)};
}

math::Fixed target_soft_radius(const MotionTable* motion, const CombatUnit& target) noexcept {
    if (target.formation_footprint) return target.formation_footprint->radius;
    return type_radius(target.footprint, motion, target.type_id, target.profile);
}

math::Fixed type_soft_radius(const CombatTable& table, const MotionTable* motion, const TypeId type_id) noexcept {
    return type_radius(table.footprint(type_id), motion, type_id, table.find_target_type(type_id));
}

bool has_aim_hardpoint(const CombatUnit& target) noexcept {
    if (target.profile == nullptr) return false;
    for (const auto& hardpoint : target.profile->hardpoints) {
        if (!hardpoint.targetable) continue;
        if (target.durability_profile != nullptr && target.durability != nullptr
            && hardpoint.hardpoint < target.durability_profile->hardpoints.size()
            && hardpoint_destroyed(*target.durability_profile, *target.durability, hardpoint.hardpoint)) continue;
        return true;
    }
    return false;
}

core::Result<TargetFootprint> formation_target_footprint(const CombatWorld& world,
    const std::span<const EntityId> members, const SquadronProfile& profile) {
    return ideal_team_footprint(members.size(), profile,
        [&](const std::size_t slot, motion_detail::Calc& calc) -> std::optional<std::pair<math::Fixed, math::Fixed>> {
            const auto* member = world.find(members[slot]);
            if (member == nullptr) return std::nullopt;
            return member_extents(member->footprint, world.motion, member->type_id, member->profile, calc);
        });
}

core::Result<TargetFootprint> formation_target_footprint(const CombatTable& table, const MotionTable* motion,
    const std::span<const std::optional<TypeId>> member_types, const SquadronProfile& profile) {
    return ideal_team_footprint(member_types.size(), profile,
        [&](const std::size_t slot, motion_detail::Calc& calc) -> std::optional<std::pair<math::Fixed, math::Fixed>> {
            const auto type_id = member_types[slot];
            if (!type_id) return std::nullopt;
            return member_extents(table.footprint(*type_id), motion, *type_id, table.find_target_type(*type_id), calc);
        });
}

core::Result<math::Fixed> projectile_target_radius(const CombatWorld& world,
    const CombatUnit& shooter, const CombatUnit* target) {
    auto radius = target != nullptr ? target_soft_radius(world.motion, *target) : math::Fixed{};
    // WWP-27: a craft contributes its own radius and its team's, except for a melee shooter.
    const bool melee = shooter.profile != nullptr && shooter.attack_distance()
        && world.table != nullptr && *shooter.attack_distance() <= world.table->melee_cutoff;
    if (target != nullptr && !melee) {
        const auto parent_id = world.container_of(target->id);
        if (parent_id != target->id) {
            if (const auto* parent = world.find(parent_id)) {
                return math::add(radius, target_soft_radius(world.motion, *parent));
            }
        }
    }
    return core::Result<math::Fixed>::success(radius);
}

namespace {
// AT-10: the single-axis hard extents of a target: X along bow/stern, Y across. A model box's Y half is the ship's length.
std::pair<math::Fixed, math::Fixed> hard_half_sizes(const MotionTable* motion, const CombatUnit& target) noexcept {
    const auto* geometry = target.formation_footprint ? &*target.formation_footprint : target.footprint;
    if (geometry != nullptr) return targeting_extents(*geometry, target.deployed_extents);
    if (const auto* footprint = motion != nullptr ? motion->footprint(target.type_id) : nullptr) {
        const auto sizes = motion->range_extents(*footprint);
        return {sizes.x, sizes.y};
    }
    if (target.profile == nullptr || !target.profile->collision) return {};
    const auto& box = *target.profile->collision;
    return {math::Fixed::from_raw((box.max.y.raw() - box.min.y.raw()) / 2),
        math::Fixed::from_raw((box.max.x.raw() - box.min.x.raw()) / 2)};
}
} // namespace

core::Result<TargetMinimumReach> target_minimum_reach(const MotionTable* motion, const CombatUnit& target,
    const math::Vec3 from, const math::Fixed minimum) {
    motion_detail::Calc calc;
    const auto [front, side] = hard_half_sizes(motion, target);
    auto fx = target.transform.rows[0][0];
    const auto fy = target.transform.rows[1][0];
    if (fx.raw() == 0 && fy.raw() == 0) fx = math::Fixed::from_raw(one_raw);
    const auto facing = calc.length(fx, fy);
    const auto along = calc.div(calc.dot(calc.sub(target.position.x, from.x), calc.sub(target.position.y, from.y), fx, fy), facing);
    TargetMinimumReach reach;
    reach.closest = calc.add(minimum, calc.abs(along).raw() > one_raw * 7071 / 10000 ? front : side);
    reach.widest = calc.add(minimum, std::max(front, side));
    if (!calc.ok()) return core::Result<TargetMinimumReach>::failure(calc.error("target minimum reach"));
    return core::Result<TargetMinimumReach>::success(reach);
}

core::Result<math::Fixed> target_attack_distance(const MotionTable* motion, const CombatUnit& target,
    const math::Vec3 from, const math::Fixed distance, const bool hardpoint_aim) {
    motion_detail::Calc calc;
    auto extension = target_soft_radius(motion, target);
    if (!hardpoint_aim) {
        const auto [x, y] = hard_half_sizes(motion, target);
        const auto dx = calc.sub(target.position.x, from.x);
        const auto dy = calc.sub(target.position.y, from.y);
        auto fx = target.transform.rows[0][0];
        const auto fy = target.transform.rows[1][0];
        if (fx.raw() == 0 && fy.raw() == 0) fx = math::Fixed::from_raw(one_raw);
        auto cosine = math::Fixed{};
        const auto length = calc.length(dx, dy);
        // A-07: a shooter on the target, or a target pointing almost straight up or down, can leave the product below
        // one raw unit; it then measures at the beam.
        const auto denominator = calc.mul(length, calc.length(fx, fy));
        if (denominator.raw() != 0) cosine = calc.div(calc.dot(dx, dy, fx, fy), denominator);
        // AT-10: a centre aim uses the target's X extent along its bow/stern, Y at its beam.
        extension = calc.abs(cosine).raw() > one_raw * 7071 / 10000 ? x : y;
    }
    const auto reach = calc.add(distance, extension);
    if (!calc.ok()) return core::Result<math::Fixed>::failure(calc.error("target attack distance"));
    return core::Result<math::Fixed>::success(reach);
}

namespace {
// The attacker's own gun when it throws grenades: `gun`, or without one the first of its body.
const WeaponProfile* grenade_gun(const CombatProfile* attacker, const WeaponProfile* gun) noexcept {
    if (gun == nullptr && attacker != nullptr) {
        const auto body = std::find_if(attacker->weapons.begin(), attacker->weapons.end(),
            [](const WeaponProfile& weapon) { return weapon.hardpoint == object_weapon; });
        if (body != attacker->weapons.end()) gun = &*body;
    }
    return gun != nullptr && gun->hardpoint == object_weapon && combat_detail::UnitCombat::is_grenade(*gun) ? gun : nullptr;
}
}

core::Result<bool> land_in_reach(const CombatTable* table, const MotionTable* motion, const CombatProfile* attacker,
    const CombatUnit& target, const math::Vec3& from, const math::Fixed distance, const std::uint32_t ordered_hardpoint,
    const std::optional<std::uint32_t> priority_override, const WeaponProfile* gun) {
    const auto* thrower = grenade_gun(attacker, gun);
    auto point = target.squad_position.value_or(target.position);
    auto reach = core::Result<math::Fixed>::success(distance);
    if (target.squad_position) {
        reach = math::add(distance, land_squad_reach_margin);
        point.z = target.position.z;
    } else {
        const auto* part = standing_hardpoint(target, ordered_hardpoint);
        if (part == nullptr && target.profile != nullptr && !target.profile->hardpoints.empty())
            part = best_hardpoint(table, attacker, target, from, priority_override);
        if (part != nullptr) {
            const auto placed = math::transform_point(target.transform, part->position);
            if (!placed) return core::Result<bool>::failure(placed.error());
            point = placed.value();
        }
        if (thrower == nullptr) reach = target_attack_distance(motion, target, from, distance, part != nullptr);
    }
    if (thrower != nullptr) {
        if (target.profile != nullptr && !math::try_add(point.z, target.profile->ranged_target_z_adjust, point.z))
            return core::Result<bool>::success(false);
        return core::Result<bool>::success(
            grenade_lob(*thrower->shot->flight, thrower->shot->speed, from, point).has_value());
    }
    if (!reach) return core::Result<bool>::failure(reach.error());
    return core::Result<bool>::success(within_range(from, point, reach.value(), RangeMetric::planar));
}

bool land_throws_grenades(const CombatProfile* attacker) noexcept { return grenade_gun(attacker, nullptr) != nullptr; }

core::Result<math::Fixed> land_approach_distance(const CombatTable* table, const MotionTable* motion,
    const CombatProfile* attacker, const CombatUnit& target, const math::Vec3& from, math::Fixed distance,
    const std::uint32_t ordered_hardpoint, const std::optional<std::uint32_t> priority_override) {
    using Result = core::Result<math::Fixed>;
    if (grenade_gun(attacker, nullptr) == nullptr) return Result::success(distance);
    const auto aim = target.squad_position.value_or(target.position);
    constexpr int cuts = 32; // of a tenth each: down to a thirtieth of the authored range
    for (int cut = 0; cut < cuts; ++cut) {
        auto end = approach_slot(from, aim, distance);
        if (!end) return Result::failure(end.error());
        end.value().z = from.z;
        const auto reached = land_in_reach(table, motion, attacker, target, end.value(), distance, ordered_hardpoint, priority_override);
        if (!reached) return Result::failure(reached.error());
        distance = math::Fixed::from_raw(distance.raw() / 10 * 9);
        if (!reached.value()) continue;
        // One more cut: the squad brakes from where the arc first reaches, so its path has to go on past that point.
        distance = math::Fixed::from_raw(distance.raw() / 10 * 9);
        break;
    }
    return Result::success(distance);
}

const CombatUnit* CombatWorld::find(const EntityId id) const noexcept {
    return detail::find_entity(units, id, [](const CombatUnit& row) { return row.id; });
}

void CombatWorld::rebuild_teams(const std::span<const Squadron> squadrons, const BattleDomain domain) {
    teams.clear();
    teams.reserve(squadrons.size());
    unit_team_slots.clear();
    // Space has its complete roster here. Land appends and sorts its teams later.
    if (domain == BattleDomain::space && !squadrons.empty()) unit_team_slots.assign(units.size(), squadrons.size());
    for (const auto& squadron : squadrons) {
        std::vector<EntityId> members;
        members.reserve(squadron.members.size());
        for (const auto member : squadron.members) {
            const auto* craft = find(member);
            if (craft == nullptr) continue;
            members.push_back(member);
            if (!unit_team_slots.empty()) {
                auto& slot = unit_team_slots[static_cast<std::size_t>(craft - units.data())];
                if (slot == squadrons.size()) slot = teams.size(); // first match in team order
            }
        }
        teams.emplace_back(squadron.container, std::move(members));
    }
}

EntityId CombatWorld::container_of(const EntityId unit) const noexcept {
    if (unit == invalid_entity_id) return invalid_entity_id;
    if (craft_containers != nullptr) {
        const auto found = craft_containers->find(unit);
        if (found != craft_containers->end()) return found->second;
    }
    // A profile miss can mean either an unprofiled craft or a nonmember.
    if (!unit_team_slots.empty()) {
        const auto* craft = find(unit);
        if (craft == nullptr) return invalid_entity_id;
        const auto slot = unit_team_slots[static_cast<std::size_t>(craft - units.data())];
        return slot == teams.size() ? invalid_entity_id : teams[slot].first;
    }
    // Hand-built worlds and land teams may have rosters independent of units.
    for (const auto& [container, members] : teams) {
        if (std::find(members.begin(), members.end(), unit) != members.end()) return container;
    }
    return invalid_entity_id;
}

const CombatUnit* CombatWorld::resolve_target(const CombatUnit* target, const math::Vec3& from) const {
    if (target == nullptr) return nullptr;
    const auto team = std::lower_bound(teams.begin(), teams.end(), target->id,
        [](const std::pair<EntityId, std::vector<EntityId>>& entry, const EntityId value) { return entry.first < value; });
    if (team == teams.end() || team->first != target->id) return target;
    // FO-04: the smallest squared distance, the first in team order on a tie.
    const auto squared = [&from](const math::Vec3& point) {
        math::detail::UInt192 total{};
        for (const auto& [a, b] : {std::pair{from.x.raw(), point.x.raw()}, std::pair{from.y.raw(), point.y.raw()},
                 std::pair{from.z.raw(), point.z.raw()}}) {
            const auto d = a >= b ? static_cast<std::uint64_t>(a) - static_cast<std::uint64_t>(b)
                                  : static_cast<std::uint64_t>(b) - static_cast<std::uint64_t>(a);
            static_cast<void>(math::detail::add_magnitude(total, math::detail::multiply_u64(d, d)));
        }
        return total;
    };
    const CombatUnit* nearest = nullptr;
    math::detail::UInt192 nearest_distance{};
    for (const auto member : team->second) {
        const auto* craft = find(member);
        if (craft == nullptr) continue;
        const auto distance = squared(craft->position);
        if (nearest == nullptr || math::detail::compare(distance, nearest_distance) < 0) {
            nearest = craft;
            nearest_distance = distance;
        }
    }
    return nearest;
}

const CombatUnit* CombatWorld::random_member(const CombatUnit* target, CombatRandom& random) const {
    if (target == nullptr) return nullptr;
    const auto team = std::lower_bound(teams.begin(), teams.end(), target->id,
        [](const std::pair<EntityId, std::vector<EntityId>>& entry, const EntityId value) { return entry.first < value; });
    if (team == teams.end() || team->first != target->id) return target;
    // WWP-19: frozen space teams already contain just the live members, in draw order.
    // Avoid rebuilding that list for each hardpoint. Other rosters can contain absent IDs.
    if (!unit_team_slots.empty()) {
        if (team->second.empty()) return nullptr;
        return find(team->second[random.uniform(0, static_cast<std::uint32_t>(team->second.size() - 1))]);
    }
    std::vector<const CombatUnit*> live;
    live.reserve(team->second.size());
    for (const auto member : team->second) {
        if (const auto* craft = find(member)) live.push_back(craft);
    }
    if (live.empty()) return nullptr;
    return live[random.uniform(0, static_cast<std::uint32_t>(live.size() - 1))];
}

std::vector<EntityId> CombatWorld::candidates(const math::Vec3& centre, const math::Fixed half, const PlayerId owner) const {
    std::vector<EntityId> found;
    candidates(centre, half, owner, found);
    return found;
}

void CombatWorld::candidates(const math::Vec3& centre, const math::Fixed half, const PlayerId owner, std::vector<EntityId>& out) const {
    if (collection == nullptr) return index.box(centre, math::Vec3{half, half, half}, owner, out);
    out.clear();
    if (half.raw() < 0) return;
    // Clip only internal cull endpoints to the representable coordinate domain.
    // The gameplay range itself remains the full authored scalar.
    const auto low = [&](const math::Fixed value) {
        constexpr auto minimum = std::numeric_limits<std::int64_t>::min();
        return math::Fixed::from_raw(value.raw() < minimum + half.raw() ? minimum : value.raw() - half.raw());
    };
    const auto high = [&](const math::Fixed value) {
        constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
        return math::Fixed::from_raw(value.raw() > maximum - half.raw() ? maximum : value.raw() + half.raw());
    };
    collection->collect(owner, CullBox{{low(centre.x), low(centre.y), low(centre.z)},
        {high(centre.x), high(centre.y), high(centre.z)}}, out);
}


std::optional<math::Fixed> target_priority(const CombatWorld& world, const CombatProfile& scanner,
    const CombatUnit& target, const std::optional<std::uint32_t> override_set) {
    const auto index = override_set ? override_set : scanner.priority_set;
    if (!index) return math::Fixed::from_raw(math::Fixed::scale);
    const auto& set = world.table->priority_sets[*index];
    const auto found = std::lower_bound(set.rows.begin(), set.rows.end(), target.type_id,
        [](const PriorityRow& row, const TypeId id) { return row.type_id < id; });
    if (found != set.rows.end() && found->type_id == target.type_id) return found->priority;
    return set.unlisted;
}

bool target_type_admissible(const CombatWorld& world, const CombatUnit& target) noexcept {
    if (target.profile == nullptr) return false;
    // WCC-25: only a type that would fail admission needs the team exception.
    if (target.profile->living_projectile_collision && target.profile->valid_target) return true;
    const auto team = std::lower_bound(world.teams.begin(), world.teams.end(), target.id,
        [](const auto& entry, const EntityId id) { return entry.first < id; });
    return team != world.teams.end() && team->first == target.id;
}

std::optional<math::Fixed> diversion_range(const FormationAttackContext& formation,
    const EntityId target, const math::Fixed divert) noexcept {
    const auto extended = math::Fixed::from_raw(divert.raw() + formation.attacker_extension.raw());
    if (formation.escort != nullptr) {
        if (damaged_by(*formation.escort, target)) return extended;
        if (formation.escort_moving) return std::nullopt;
    }
    for (const auto* member : formation.members)
        if (member != nullptr && damaged_by(*member, target)) return extended;
    return divert;
}

core::Result<bool> formation_can_attack(const CombatWorld& world, const CombatUnit& target,
    const math::Fixed base_divert, const math::Vec3 anchor, const FormationAttackContext& formation) {
    if (!formation.present || !formation.allows_divert) return core::Result<bool>::success(false);
    // WMV-17: an unbounded diversion needs neither a team lookup nor damage history.
    if (formation.unbounded) return core::Result<bool>::success(true);
    const auto parent = world.container_of(target.id);
    const auto range = diversion_range(formation, parent != invalid_entity_id ? parent : target.id, base_divert);
    if (!range) return core::Result<bool>::success(false);
    const auto divert = *range;
    if (within_range(anchor, target.position, divert, RangeMetric::planar))
        return core::Result<bool>::success(true);
    const auto* leader = formation.leader;
    if (leader == nullptr || leader->profile == nullptr || !leader->attack_distance())
        return core::Result<bool>::success(false);
    // A negative allowance (a mod authors -1.0) has no circle to test from: nothing is admitted (unverified against
    // the debug build, chosen as the least visible reading).
    if (divert.raw() < 0) return core::Result<bool>::success(false);
    // WMV-17: test attack reach from the allowance circle, using the formation's leader.
    motion_detail::Calc calc;
    auto direction = math::normalize(math::Vec2{
        calc.sub(target.position.x, anchor.x), calc.sub(target.position.y, anchor.y)});
    if (!direction) return core::Result<bool>::failure(direction.error());
    const math::Vec3 edge{calc.add(anchor.x, calc.mul(direction.value().x, divert)),
        calc.add(anchor.y, calc.mul(direction.value().y, divert)), anchor.z};
    if (!calc.ok()) return core::Result<bool>::failure(calc.error("formation attack admission"));
    auto reach = target_attack_distance(world.motion, target, edge, *leader->targeting_range(), false);
    if (!reach) return core::Result<bool>::failure(reach.error());
    return core::Result<bool>::success(within_range(edge, target.position, reach.value(), RangeMetric::planar));
}

core::Result<void> finish_squadron_target(const CombatWorld& world, const CombatUnit& unit,
    CombatState& state, const FormationAttackContext& formation, const EntityId formation_target, const bool same_cell) {
    if (!formation.present || state.attack_target == invalid_entity_id || state.direct || same_cell
        || state.attack_target == formation_target) return core::Result<void>::success();
    const auto* target = world.find(state.attack_target);
    bool in_reach = false;
    if (target != nullptr && unit.profile != nullptr && unit.attack_distance()) {
        // WDF-14: reach reads the held container's position and extent, not an aimed member.
        auto reach = target_attack_distance(world.motion, *target, unit.position, *unit.targeting_range(), false);
        if (!reach) return core::Result<void>::failure(reach.error());
        in_reach = within_range(unit.position, target->position, reach.value(), RangeMetric::planar);
    }
    if (!in_reach) {
        state.attack_target = invalid_entity_id;
        state.attack_hardpoint = no_hardpoint;
        state.direct = false;
    }
    return core::Result<void>::success();
}

namespace combat_detail {

UnitCombat::UnitCombat(const CombatWorld& world, const CombatUnit& unit, TargetOnly)
        : world_(world), unit_(unit), profile_(*unit.profile), charged_blast_(unit.charged_blast) {
    TargetScan::from(*unit.combat).apply_to(state_);
}

CombatState UnitCombat::target_state(const math::Fixed divert, const EntityId formation_target,
    const math::Vec3 diversion_anchor, const FormationAttackContext* formation) {
    formation_context_ = formation;
    scan_divert_ = formation == nullptr || (formation->present && formation->allows_divert) ? divert : math::Fixed{};
    diversion_anchor_ = diversion_anchor;
    formation_target_ = formation_target;
    // WSQ-41 reads the eligible hostile base before autonomous targeting. Native escort
    // destinations are excluded; the model's object attack-move also uses escort mode,
    // distinguished by its retained diversion kind. Scan priority does not veto adoption.
    if (!state_.direct && formation != nullptr && formation->present && unit_.attack_distance()
        && !adopt_attack_target(formation->base_attack_target, formation->base_attack_hardpoint)) {
        // Invalid arithmetic asserts in debug; release keeps the input state without scanning.
        assert(!error_ && "formation adoption range arithmetic failed");
        return *unit_.combat;
    }
    ship_target();
    return std::move(state_);
}

TargetScan UnitCombat::target_scan(const math::Fixed divert, const EntityId formation_target,
    const math::Vec3 diversion_anchor, const FormationAttackContext* formation) {
    formation_context_ = formation;
    scan_divert_ = formation == nullptr || (formation->present && formation->allows_divert) ? divert : math::Fixed{};
    diversion_anchor_ = diversion_anchor;
    formation_target_ = formation_target;
    if (!state_.direct && formation != nullptr && formation->present && unit_.attack_distance()
        && !adopt_attack_target(formation->base_attack_target, formation->base_attack_hardpoint)) {
        assert(!error_ && "formation adoption range arithmetic failed");
        return TargetScan::from(*unit_.combat);
    }
    ship_target();
    return TargetScan::from(state_);
}

void UnitCombat::point_object_turret_target(const BattleDomain domain) {
    for (std::size_t slot = 0; slot < profile_.weapons.size(); ++slot) {
        const auto& weapon = profile_.weapons[slot];
        auto& state = state_.weapons[slot];
        if (!state.turret) continue;
        auto& turret = *state.turret;
        turret.ready = false;
        // An inactive body turret must not reject the target of an active mount.
        if (!unit_.deployment_allows(weapon)) { turret.target = invalid_entity_id; continue; }
        const auto* held = unit_.barrage_point ? unit_.barrage_point : world_.find(state_.attack_target);
        const auto* target = unit_.barrage_point ? held : world_.resolve_target(held, unit_.position);
        if (!target || (!unit_.barrage_point && !hostile(*target))) { turret.target = invalid_entity_id; continue; }
        turret.target = target->id;
        // FC-60: retained range loss holds the last pose; only target clear starts FC-61 idle.
        if (!unit_.attack_distance()) continue;
        // WDF-14: in space the reach and the minimum distance run to a held squadron's container; the turret points at a craft.
        const bool squadron = domain != BattleDomain::land && target != held;
        if (squadron) {
            if (!okay_to_attack(*held, *unit_.targeting_range())) continue;
        } else if (world_.squad_reach && !unit_.barrage_point) {
            if (!in_squad_reach(*target, *unit_.targeting_range(), &weapon)) continue;
        } else {
            const auto reach = take(target_attack_distance(world_.motion, *target, unit_.position,
                *unit_.targeting_range(), has_aim_hardpoint(*target)));
            if (!within_range(unit_.position, target->position, reach, RangeMetric::planar)) continue;
        }
        if (!squadron && (domain == BattleDomain::land
                ? strictly_within_range(unit_.position, target->position, profile_.min_attack_distance, RangeMetric::planar)
                : profile_.min_attack_distance.raw() > 0 && within_range(unit_.position, target->position,
                    math::Fixed::from_raw(profile_.min_attack_distance.raw() - 1), RangeMetric::planar))) continue;
        // FS-33/FC-60/FD-51: geometry refusal clears; aiming keeps the target for later calls.
        if (!point_object_turret(static_cast<std::uint32_t>(slot), weapon, turret, *target)) {
            turret.target = invalid_entity_id;
            // LC-29/32: the land order or another gun can still own this target.
            if (domain == BattleDomain::land) continue;
            state_.attack_target = invalid_entity_id;
            state_.attack_hardpoint = no_hardpoint;
            state_.direct = false;
        }
    }
}

[[nodiscard]] math::Fixed UnitCombat::member_attack_reach(const CombatUnit& target, const math::Vec3& from) {
    return take(target_attack_distance(world_.motion, target, from, *unit_.targeting_range(), false));
}

bool UnitCombat::in_squad_reach(const CombatUnit& target, const math::Fixed distance, const WeaponProfile* gun) {
    const auto ordered = state_.direct && target.id == state_.attack_target ? state_.attack_hardpoint : no_hardpoint;
    return take(land_in_reach(world_.table, world_.motion, &profile_, target, unit_.squad_position.value_or(unit_.position),
        distance, ordered, unit_.priority_override, gun));
}

[[nodiscard]] bool UnitCombat::in_attack_range(const CombatUnit& target) {
        if (!unit_.attack_distance()) return false;
        if (world_.squad_reach) return in_squad_reach(target, *unit_.targeting_range());
        if (within_range(unit_.position, target.position, *unit_.targeting_range(), RangeMetric::planar)) return true;
        return within_range(unit_.position, target.position, member_attack_reach(target, unit_.position), RangeMetric::planar);
    }

[[nodiscard]] bool UnitCombat::in_immobile_reach(const CombatUnit& target) {
        if (profile_.min_attack_distance.raw() > 0 && within_range(unit_.position, target.position,
                math::Fixed::from_raw(profile_.min_attack_distance.raw() - 1), RangeMetric::planar)) return false;
        return in_attack_range(target);
    }

[[nodiscard]] UnitCombat::Suitability UnitCombat::ship_suitable(const CombatUnit& target, const BattleDomain domain) {
        Suitability result;
        if (target.profile == nullptr || !hostile(target) || !visible_to_me(target)) return result;
        // WCC-25: the held team object bypasses type admission; its members do not.
        if (!target_type_admissible(world_, target)
            || target.in_limbo || (target.durability && target.durability->hull.raw() <= 0)
            || (target.profile->special_weapon && !target.profile->star_base)) return result;
        if (domain == BattleDomain::land) {
            // Standalone land objects use the same weapon gates as squad leaders.
            if (profile_.weapons.empty() || !land_can_engage(target)) return result;
            result.priority = priority(target);
            result.suitable = result.priority.has_value();
            return result;
        }
        bool armed = false;
        for (const auto& weapon : profile_.weapons) {
            if (weapon_up(weapon) && !restricted(weapon, target)) {
                armed = true;
                break;
            }
        }
        if (!armed) return result;
        result.priority = priority(target);
        if (!result.priority) return result;
        // T-08: an object that cannot move has no formation, so nothing but its own reach admits a target.
        if (unit_.immobile) {
            result.suitable = in_immobile_reach(target);
            return result;
        }
        // WSQ-42/45: the member-centred collection box only supplies candidates. A held
        // formation target, own attack reach, or diversion from the formation's destination
        // admits a candidate; guard's destination is the guarded unit, not the scanning craft.
        const bool formation_held = (formation_context_ == nullptr || formation_context_->present)
            && formation_target_ != invalid_entity_id
            && target.id == formation_target_;
        const bool own_held = (formation_context_ == nullptr || !formation_context_->present)
            && target.id == state_.attack_target;
        result.suitable = own_held || formation_held || in_attack_range(target);
        if (!result.suitable && diversion_anchor_ && unit_.attack_distance() && formation_context_ != nullptr
            && formation_context_->present && formation_context_->allows_divert) {
            result.suitable = take(formation_can_attack(world_, target, scan_divert_, *diversion_anchor_, *formation_context_));
        } else if (!result.suitable && diversion_anchor_ && unit_.attack_distance() && formation_context_ == nullptr) {
            const auto reach = take(math::add(*unit_.targeting_range(), scan_divert_));
            result.suitable = within_range(*diversion_anchor_, target.position, reach, RangeMetric::planar)
                || within_range(*diversion_anchor_, target.position,
                    take(math::add(member_attack_reach(target, *diversion_anchor_), scan_divert_)), RangeMetric::planar);
        }
        return result;
    }

core::Result<CombatState> UnitCombat::retaliation_state(const CombatUnit& attacker,
    const math::Fixed divert, const math::Vec3 anchor, const FormationAttackContext* formation) {
    formation_context_ = formation;
    scan_divert_ = divert;
    diversion_anchor_ = anchor;
    if (state_.direct || !unit_.weapons_enabled || (profile_.attack_category_restrictions & categories(attacker)) != 0
        || (attacker.profile && attacker.profile->special_weapon)
        || (unit_.durability && unit_.durability->hull.raw() <= 0)
        || (formation && formation->present && !formation->allows_divert)) {
        return core::Result<CombatState>::success(std::move(state_));
    }
    const auto admitted = ship_suitable(attacker);
    if (error_) return core::Result<CombatState>::failure(*error_);
    const auto* current = world_.find(state_.attack_target);
    const auto held_priority = current ? priority(*current) : std::nullopt;
    // WTA-29: strictly lower priority wins; neither damage nor distance breaks a tie.
    if (admitted.suitable && admitted.priority && (!current || !held_priority
        || *admitted.priority < *held_priority)) {
        state_.attack_target = attacker.id;
        state_.attack_hardpoint = no_hardpoint;
        state_.direct = false;
    }
    return core::Result<CombatState>::success(std::move(state_));
}

[[nodiscard]] bool UnitCombat::damaged(const CombatUnit& target) {
        if (target.durability_profile == nullptr || target.durability == nullptr) return false;
        // hull / max hull <= Health_Low_Percent_Threshold, exactly: hull <= fraction x max hull.
        const auto limit = take(math::multiply(world_.rules->damaged_fraction, target.durability_profile->max_hull));
        if (target.durability->hull <= limit) return true;
        // WCC-16: a type that dies with its hardpoints shows the lesser of the hull fraction and the
        // combined destroyable-hardpoint fraction S/T, so a low S/T also counts as damaged.
        if (!target.durability_profile->destroyed_with_hardpoints) return false;
        std::int64_t maximum = 0;
        std::int64_t current = 0;
        const auto& profile_hardpoints = target.durability_profile->hardpoints;
        for (std::size_t index = 0; index < profile_hardpoints.size() && index < target.durability->hardpoints.size();
             ++index) {
            if (!profile_hardpoints[index].destroyable) continue;
            maximum += profile_hardpoints[index].max_health.raw();
            current += target.durability->hardpoints[index].raw();
        }
        if (maximum <= 0) return false;
        const auto hardpoint_limit = take(math::multiply(world_.rules->damaged_fraction, math::Fixed::from_raw(maximum)));
        return current <= hardpoint_limit.raw();
    }

[[nodiscard]] bool UnitCombat::better(const CombatUnit& candidate, const std::optional<math::Fixed> candidate_priority,
        const CombatUnit* current, const std::optional<math::Fixed> current_priority) {
        if (!candidate_priority) return false;
        if (!current_priority || current == nullptr) return true;
        if (state_.direct && current->id == state_.attack_target) return false;
        const auto current_damaged = damaged(*current);
        if (current_damaged != damaged(candidate)) return !current_damaged;
        if (*current_priority > *candidate_priority) return true;
        for (const auto& weapon : profile_.weapons) {
            if (weapon.hardpoint != object_weapon || !unit_.deployment_allows(weapon)) continue;
            const bool current_hit = !restricted(weapon, *current) && land_turret_bears(weapon, *current);
            if (current_hit != (!restricted(weapon, candidate) && land_turret_bears(weapon, candidate))) return !current_hit;
        }
        return math::detail::compare(squared(unit_.position, candidate.position, RangeMetric::planar),
                   squared(unit_.position, current->position, RangeMetric::planar)) < 0;
    }

[[nodiscard]] std::pair<const CombatUnit*, std::optional<math::Fixed>> UnitCombat::scan(const BattleDomain domain) {
        if (world_.frame < state_.next_scan_frame) return {nullptr, std::nullopt};
        // WST-10: a cloaked unit does not scan, and its next scan frame stays as it was.
        if (unit_.stealth_on) return {nullptr, std::nullopt};
        CombatRandom random(world_.seed, world_.frame, unit_.id, ship_slot);
        state_.next_scan_frame = world_.frame + logical_frames_per_second
            + random.uniform(0, logical_frames_per_second / 2U);
        if (!unit_.targeting_range() || unit_.targeting_range()->raw() <= 0) return {nullptr, std::nullopt};
        // WSQ-42: a member's formation contributes the diversion allowance to its own scan.
        const auto range = take(math::add(*unit_.targeting_range(), scan_divert_));
        if (error_) return {nullptr, std::nullopt};
        const auto count = world_.players.size();
        auto index = static_cast<std::size_t>(random.uniform(0, static_cast<std::uint32_t>(count - 1U)));
        const CombatUnit* found = nullptr;
        std::optional<math::Fixed> carried;
        static thread_local std::vector<EntityId> found_ids; // one worker's query memory; the scan never nests
        if (domain != BattleDomain::space) {
            for (std::size_t visit = 0; visit < count; ++visit) {
                const auto& player = world_.players[index];
                index = (index + 1U) % count;
                if (!world_.hostile(unit_.owner, player.player_id)) continue;
                const CombatUnit* best = nullptr;
                bool stop = false;
                world_.candidates(unit_.position, range, player.player_id, found_ids);
                for (const auto id : found_ids) {
                    const auto* candidate = world_.find(id);
                    if (candidate == nullptr || candidate->opportunity_fire_prevented) continue; // POF-02
                    const auto suitability = ship_suitable(*candidate, domain);
                    if (!suitability.suitable || !better(*candidate, suitability.priority, best, carried)) continue;
                    best = candidate;
                    carried = suitability.priority;
                    if (candidate->id == state_.attack_target && carried->raw() == one_raw) {
                        stop = true;
                        break;
                    }
                }
                if (best != nullptr) found = best;
                if (stop) break;
            }
            return {found, carried};
        }
        // Space-domain fast path: hoist per-scanner invariants (armed weapons, priority set,
        // object-weapon flag) and test cheap priority/damage/distance ordering before expensive
        // attack-reach and formation-diversion geometry.
        bool any_up_weapon = false;
        bool any_unrestricted_up_weapon = false;
        bool has_object_weapon = false;
        for (const auto& weapon : profile_.weapons) {
            if (weapon.hardpoint == object_weapon && unit_.deployment_allows(weapon)) has_object_weapon = true;
            if (weapon_up(weapon)) {
                any_up_weapon = true;
                if (weapon.category_restrictions == 0U) any_unrestricted_up_weapon = true;
            }
        }
        if (!any_up_weapon) return {nullptr, std::nullopt};
        const auto resolved_set_index = unit_.priority_override ? unit_.priority_override : profile_.priority_set;
        const PrioritySet* const priority_set = (resolved_set_index && world_.table != nullptr)
            ? &world_.table->priority_sets[*resolved_set_index] : nullptr;
        bool has_last_prio = false;
        TypeId last_prio_type{};
        std::optional<math::Fixed> last_prio_val;
        const auto fast_priority = [&](const CombatUnit& target) -> std::optional<math::Fixed> {
            if (priority_set == nullptr) return math::Fixed::from_raw(one_raw);
            if (has_last_prio && target.type_id == last_prio_type) return last_prio_val;
            const auto found_row = std::lower_bound(priority_set->rows.begin(), priority_set->rows.end(), target.type_id,
                [](const PriorityRow& row, const TypeId id) { return row.type_id < id; });
            last_prio_type = target.type_id;
            last_prio_val = found_row != priority_set->rows.end() && found_row->type_id == target.type_id
                ? found_row->priority : priority_set->unlisted;
            has_last_prio = true;
            return last_prio_val;
        };
        const auto armed_for = [&](const CombatUnit& target) -> bool {
            if (any_unrestricted_up_weapon) return true;
            for (const auto& weapon : profile_.weapons) {
                if (weapon_up(weapon) && !restricted(weapon, target)) return true;
            }
            return false;
        };
        const bool has_attack_dist = unit_.attack_distance().has_value();
        const bool formation_allows_divert = diversion_anchor_ && has_attack_dist && formation_context_ != nullptr
            && formation_context_->present && formation_context_->allows_divert;
        const bool raw_divert = diversion_anchor_ && has_attack_dist && formation_context_ == nullptr;
        const bool check_formation_held = (formation_context_ == nullptr || formation_context_->present)
            && formation_target_ != invalid_entity_id;
        const bool check_own_held = (formation_context_ == nullptr || !formation_context_->present);
        const auto in_space_reach = [&](const CombatUnit& target) -> bool {
            if (unit_.immobile) return in_immobile_reach(target);
            if ((check_own_held && target.id == state_.attack_target)
                || (check_formation_held && target.id == formation_target_)
                || in_attack_range(target)) {
                return true;
            }
            if (formation_allows_divert) {
                return take(formation_can_attack(world_, target, scan_divert_, *diversion_anchor_, *formation_context_));
            }
            if (raw_divert) {
                const auto reach = take(math::add(*unit_.targeting_range(), scan_divert_));
                return within_range(*diversion_anchor_, target.position, reach, RangeMetric::planar)
                    || within_range(*diversion_anchor_, target.position,
                        take(math::add(member_attack_reach(target, *diversion_anchor_), scan_divert_)), RangeMetric::planar);
            }
            return false;
        };
        for (std::size_t visit = 0; visit < count; ++visit) {
            const auto& player = world_.players[index];
            index = (index + 1U) % count;
            if (!world_.hostile(unit_.owner, player.player_id)) continue;
            const CombatUnit* best = nullptr;
            bool best_damaged = false;
            bool best_damaged_ready = false;
            bool best_dist_ready = false;
            math::detail::UInt192 best_dist_sq{};
            bool stop = false;
            world_.candidates(unit_.position, range, player.player_id, found_ids);
            for (const auto id : found_ids) {
                const auto* candidate = world_.find(id);
                if (candidate == nullptr || candidate->opportunity_fire_prevented) continue; // POF-02
                if (candidate->profile == nullptr || (candidate->owner != player.player_id && !hostile(*candidate))
                    || !visible_to_me(*candidate)) continue;
                if (candidate->in_limbo || (candidate->durability && candidate->durability->hull.raw() <= 0)
                    || (candidate->profile->special_weapon && !candidate->profile->star_base)
                    || !target_type_admissible(world_, *candidate)) continue;
                if (!armed_for(*candidate)) continue;
                const auto cand_priority = fast_priority(*candidate);
                if (!cand_priority) continue;
                bool cand_damaged = false;
                bool cand_damaged_computed = false;
                bool cand_dist_ready = false;
                math::detail::UInt192 cand_dist_sq{};
                if (best != nullptr && carried) {
                    if (state_.direct && best->id == state_.attack_target) continue;
                    if (!best_damaged_ready) {
                        best_damaged = damaged(*best);
                        best_damaged_ready = true;
                    }
                    cand_damaged = damaged(*candidate);
                    cand_damaged_computed = true;
                    if (best_damaged != cand_damaged) {
                        if (best_damaged) continue;
                    } else if (!(*carried > *cand_priority)) {
                        bool decided = false;
                        bool wins = false;
                        if (has_object_weapon) {
                            for (const auto& weapon : profile_.weapons) {
                                if (weapon.hardpoint != object_weapon || !unit_.deployment_allows(weapon)) continue;
                                const bool current_hit = !restricted(weapon, *best) && land_turret_bears(weapon, *best);
                                const bool cand_hit = !restricted(weapon, *candidate) && land_turret_bears(weapon, *candidate);
                                if (current_hit != cand_hit) {
                                    decided = true;
                                    wins = !current_hit;
                                    break;
                                }
                            }
                        }
                        if (decided) {
                            if (!wins) continue;
                        } else {
                            if (!best_dist_ready) {
                                best_dist_sq = squared(unit_.position, best->position, RangeMetric::planar);
                                best_dist_ready = true;
                            }
                            cand_dist_sq = squared(unit_.position, candidate->position, RangeMetric::planar);
                            cand_dist_ready = true;
                            if (math::detail::compare(cand_dist_sq, best_dist_sq) >= 0) continue;
                        }
                    }
                }
                if (!in_space_reach(*candidate)) continue;
                best = candidate;
                carried = cand_priority;
                best_damaged_ready = cand_damaged_computed;
                if (cand_damaged_computed) best_damaged = cand_damaged;
                best_dist_ready = cand_dist_ready;
                if (cand_dist_ready) best_dist_sq = cand_dist_sq;
                if (candidate->id == state_.attack_target && carried->raw() == one_raw) {
                    stop = true;
                    break;
                }
            }
            if (best != nullptr) found = best;
            if (stop) break;
        }
        return {found, carried};
    }

namespace {

// WCC-15: a tracked unit's estimated time to death (durability.hpp).
[[nodiscard]] std::optional<math::Fixed> time_to_death(const CombatUnit& unit) noexcept {
    return tactical::time_to_death(*unit.durability_profile, *unit.durability);
}

[[nodiscard]] bool damage_tracked(const CombatUnit& unit) noexcept {
    return unit.durability_profile != nullptr && unit.durability != nullptr && unit.durability_profile->damage_tracking;
}

} // namespace

bool UnitCombat::sticky(const CombatUnit& target) const {
    // A squadron's team container sums its tracked craft (an untracked craft adds nothing); any
    // other target without damage tracking is never sticky.
    std::optional<math::Fixed> time{math::Fixed{}};
    const auto team = std::lower_bound(world_.teams.begin(), world_.teams.end(), target.id,
        [](const auto& entry, const EntityId id) { return entry.first < id; });
    if (team != world_.teams.end() && team->first == target.id) {
        for (const auto member_id : team->second) {
            const auto* member = world_.find(member_id);
            if (member == nullptr || !damage_tracked(*member)) continue;
            const auto member_time = time_to_death(*member);
            // Both are at least 0: a sum beyond Fixed's range is "never" too.
            if (!member_time || member_time->raw() > std::numeric_limits<std::int64_t>::max() - time->raw()) return false;
            time = math::Fixed::from_raw(time->raw() + member_time->raw());
        }
    } else {
        if (!damage_tracked(target)) return false;
        time = time_to_death(target);
        if (!time) return false;
    }
    // The threshold is the scanner's type's (a squadron craft: its leader's type); a runtime
    // override from Lua is not bound. A type that authors none has 0 (debug build).
    const auto* threshold_profile = &profile_;
    if (formation_context_ != nullptr && formation_context_->leader != nullptr
        && formation_context_->leader->profile != nullptr) threshold_profile = formation_context_->leader->profile;
    return *time <= threshold_profile->stickiness;
}

bool UnitCombat::adopt_attack_target(const EntityId target, const std::uint32_t hardpoint_index) {
    const auto* base = world_.find(target);
    if (base == nullptr || base->profile == nullptr || !hostile(*base) || base->in_limbo
        || (base->durability && base->durability->hull.raw() <= 0)
        || (base->profile->special_weapon && !base->profile->star_base) || !target_type_admissible(world_, *base))
        return true;
    // WSQ-41/AT-10: adoption uses the centre and facing hard extent unless the base destination actually names a
    // standing hardpoint. Choosing a nearer firing hardpoint here can admit an out-of-range destination.
    const auto* hardpoint = standing_hardpoint(*base, hardpoint_index);
    const auto point = hardpoint != nullptr
        ? ordered_aim_point(world_.table, &profile_, *base, unit_.position, hardpoint->hardpoint, unit_.priority_override)
        : base->position;
    const auto reach = take(target_attack_distance(world_.motion, *base, unit_.position,
        *unit_.targeting_range(), hardpoint != nullptr));
    if (error_) return false;
    const bool too_close = profile_.min_attack_distance.raw() > 0 && within_range(unit_.position,
        point, math::Fixed::from_raw(profile_.min_attack_distance.raw() - 1), RangeMetric::planar);
    if (!too_close && within_range(unit_.position, point, reach, RangeMetric::planar)) {
        state_.attack_target = base->id;
        state_.attack_hardpoint = hardpoint_index;
        state_.direct = true;
        // T-10: the lock hands the target and the order's hardpoint to every weapon hardpoint.
        if (unit_.ship) hand_all(base->id, hardpoint_index);
    }
    return true;
}

void UnitCombat::ship_target(const BattleDomain domain) {
        domain_ = domain;
        // OR-12 (debug build): before its own choice, an unlocked ship locks the unit its order names as soon
        // as it can fire at it, as a squadron does its formation's (WSQ-41), even when it is marked against opportunity
        // fire (POF-02). The held-target checks below then apply to it. A failed range sum ends the step (run()).
        // A destination the ship cannot see is not one it can fire at: locking it would only have the held-target check
        // drop it again, ending every targeting turn before the ship's own choice.
        const auto* destination = !state_.direct && unit_.order_target != invalid_entity_id
            ? world_.find(unit_.order_target) : nullptr;
        if (destination != nullptr && visible_to_me(*destination) && unit_.attack_distance()
            && !adopt_attack_target(destination->id, unit_.order_hardpoint)) return;
        const CombatUnit* current = nullptr;
        if (state_.attack_target != invalid_entity_id) {
            // WSQ-45: suitability and replacement read the held object. FO-04's nearest
            // live member is resolved separately when the weapon aims and fires.
            current = world_.find(state_.attack_target);
            // FS-09/FD-06: discovering a dead held target clears and ends this
            // targeting turn. Detachment never makes the retained scan due.
            if (current == nullptr || (current->durability && current->durability->hull.raw() <= 0)) {
                state_.attack_target = invalid_entity_id;
                state_.attack_hardpoint = no_hardpoint;
                state_.direct = false;
                return;
            }
            // FT-01/FO-03/OR-23: fog does not cancel the team's explicit hardpoint
            // during its approach. R-08 still tests visibility on every firing attempt.
            const bool approaching_hardpoint = unit_.approaching_ordered_hardpoint && state_.direct
                && !current->in_limbo && stealth_targetable(*current)
                && standing_hardpoint(*current, state_.attack_hardpoint) != nullptr;
            if (!hostile(*current) || (!visible_to_me(*current) && !approaching_hardpoint)) {
                state_.attack_target = invalid_entity_id;
                state_.attack_hardpoint = no_hardpoint;
                state_.direct = false;
                return;
            }
        }
        // FT-07: an idle craft holds fire; target-only member preparation bypasses this gate.
        if (unit_.squadron_idle) {
            state_.attack_target = invalid_entity_id;
            state_.direct = false;
            return;
        }
        // WSQ-42/43: squadron members were prepared and shared before the firing phase.
        // Keep FT-07's clear above: a move/stop can remove the team's target between scans.
        if (unit_.target_prepared) return;
        if (!unit_.attack_distance()) return;
        if (state_.attack_target == invalid_entity_id) {
            if (unit_.opportunity_fire_prevented) return; // POF-02: a marked unit picks no target of its own
            const auto [found, found_priority] = scan(domain);
            static_cast<void>(found_priority);
            if (found != nullptr) {
                state_.attack_target = found->id;
                state_.direct = false;
                keep_scanned_hardpoint(*found);
            }
            return;
        }
        if (state_.direct) return;
        const auto current_state = ship_suitable(*current, domain);
        // WCC-14: a suitable target is kept without a scan at priority 1.0 or while sticky (WCC-15).
        // Stickiness is only read when a scan is due: before that the scan finds nothing anyway.
        if (current_state.suitable && current_state.priority && (current_state.priority->raw() == one_raw
            || (world_.frame >= state_.next_scan_frame && sticky(*current)))) return;
        const auto [found, found_priority] = scan(domain);
        if (found == nullptr || found->id == current->id) {
            // T-08 keeps in-range space targets. LC-29 also drops an unsuitable land hold between scans.
            if ((domain == BattleDomain::land && !current_state.suitable)
                || (unit_.immobile && !in_immobile_reach(*current))) {
                state_.attack_target = invalid_entity_id;
                state_.attack_hardpoint = no_hardpoint;
            }
            return;
        }
        if (current_state.suitable && !better(*found, found_priority, current, current_state.priority)) return;
        state_.attack_target = found->id;
        keep_scanned_hardpoint(*found);
    }

void UnitCombat::keep_scanned_hardpoint(const CombatUnit& found) {
        // T-09/T-10: an object without a locomotor, or a ship, takes the target's best hardpoint when
        // its scan takes the target, and keeps it (combat_fire run()).
        if (!keeps_hardpoint()) return;
        const auto* best = best_hardpoint(world_.table, &profile_, found, unit_.position, unit_.priority_override);
        state_.attack_hardpoint = best != nullptr ? best->hardpoint : no_hardpoint;
    }

} // namespace combat_detail

CombatState target_combat(const CombatWorld& world, const CombatUnit& unit, const math::Fixed divert,
    const EntityId formation_target, const math::Vec3 diversion_anchor, const FormationAttackContext* formation) {
    if (unit.profile == nullptr || unit.combat == nullptr) return unit.combat != nullptr ? *unit.combat : CombatState{};
    return combat_detail::UnitCombat(world, unit).target_state(divert, formation_target, diversion_anchor, formation);
}

TargetScan target_combat_scan(const CombatWorld& world, const CombatUnit& unit, const math::Fixed divert,
    const EntityId formation_target, const math::Vec3 diversion_anchor, const FormationAttackContext* formation) {
    if (unit.profile == nullptr || unit.combat == nullptr) {
        return unit.combat != nullptr ? TargetScan::from(*unit.combat) : TargetScan{};
    }
    return combat_detail::UnitCombat(world, unit, combat_detail::UnitCombat::TargetOnly{})
        .target_scan(divert, formation_target, diversion_anchor, formation);
}

core::Result<CombatState> retaliate_combat(const CombatWorld& world, const CombatUnit& unit,
    const CombatUnit& attacker, const math::Fixed divert, const math::Vec3 anchor,
    const FormationAttackContext* formation) {
    if (!unit.profile || !unit.combat) return core::Result<CombatState>::success(
        unit.combat ? *unit.combat : CombatState{});
    return combat_detail::UnitCombat(world, unit).retaliation_state(attacker, divert, anchor, formation);
}

} // namespace detail
} // namespace eawr::sim::tactical
