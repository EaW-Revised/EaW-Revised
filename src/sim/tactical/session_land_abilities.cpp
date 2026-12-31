#include "session_impl.hpp"
#include "session_land_chase.hpp"
#include "session_land_control.hpp"
#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"
#include "tactical_internal.hpp"
#include "eawr/core/text.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "rocket_internal.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <set>
#include <string>

// Land ability dispatch, group G1 (#3238, docs/behaviour/walks/land-abilities.md): the unit switch with its enabled gate
// (WLAB-02, -05, -06, -07), company delegation (WLAB-03), the timer choice per kind on the shared slot timers (WLAB-09), the
// kinds with no no-target branch (WLAB-10), the handler lookup by name (WLAB-11), the range context of a targeted order
// (WLAB-77) and the per-tick expiry. The effects of the kinds are not here: a group registers them in
// LandSessionContent::ability_effects, and a kind with no registered effect fails closed.
namespace eawr::sim::tactical {
namespace {

enum class Why : std::uint8_t {
    applied,
    unit_gone,          // the addressed unit is not live
    not_held,           // no unit holds the ability (WLAB-02)
    already_on,         // a switch-on while the ability is on (WLAB-02)
    not_on,             // a switch-off of an ability that is not on
    no_autofire,        // the ability does not support autofire
    no_target_branch,   // WLAB-10: no unit-level branch for a no-target switch
    no_handler,         // WLAB-11: the nested handler the ability names is not bound
    no_effect,          // no effect registered for the kind: it fails closed
    admit_refused,      // the effect refused the switch-on
    builder_busy,
    target_gone,        // the named target is not live
    bad_target,         // the target is an object or a point the kind does not take, or on the wrong side
    too_far, too_close, // WLAB-77
    gate,               // WLAB-06, WLAB-07: `refusal` names the step
    not_ready,          // the shared timer says the ability is not ready
};
struct Outcome {
    Why why{Why::applied};
    AbilityRefusal refusal{AbilityRefusal::none};
    [[nodiscard]] bool ok() const noexcept { return why == Why::applied; }
};

[[nodiscard]] math::Fixed weapon_range_limit(const CombatProfile* profile) {
    return profile && profile->max_attack_distance ? *profile->max_attack_distance
        : math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
}

[[nodiscard]] std::string describe(const Outcome& outcome) {
    switch (outcome.why) {
    case Why::applied: return "applied";
    case Why::unit_gone: return "the unit is not live";
    case Why::not_held: return "no unit of the squad holds the ability";
    case Why::already_on: return "the ability is already on";
    case Why::not_on: return "the ability is not on";
    case Why::no_autofire: return "the ability does not support autofire";
    case Why::no_target_branch: return "the kind starts only through a targeted order (WLAB-10)";
    case Why::no_handler: return "the nested handler named by GUI_Activated_Ability_Name is not bound (WLAB-11)";
    case Why::no_effect: return "the kind has no land effect yet";
    case Why::admit_refused: return "the effect refused the switch-on";
    case Why::builder_busy: return "the deploying member cannot change phase";
    case Why::target_gone: return "the target is not live";
    case Why::bad_target: return "the target is not one this kind takes (WLAB-77)";
    case Why::too_far: return "the target is out of range (WLAB-77)";
    case Why::too_close: return "the target is too close (WLAB-77)";
    case Why::gate: return std::string("the enabled gate refused: ") + std::string(to_string(outcome.refusal));
    case Why::not_ready: return "the ability is not ready";
    }
    return "refused";
}

// The units of one squad, ascending id: the members that are still live.
// The live member of squad `id` nearest to `from` in plan, the first in squad order on a tie; `id` itself when it is no squad.
[[nodiscard]] EntityId land_nearest_member(const session_detail::LandSession& land, const std::vector<LiveUnit>& live,
    const EntityId id, const math::Vec3& from) {
    const auto squads = land.movement.squads();
    const auto squad = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == id; });
    if (squad == squads.end()) return id;
    const auto index = static_cast<std::size_t>(squad - squads.begin());
    auto result = id;
    std::optional<math::Fixed> nearest;
    for (const auto& member : land.movement.members()) {
        const auto* body = member.squad == index ? session_detail::land_live_unit(live, member.object) : nullptr;
        math::Vec2 delta;
        math::Fixed distance;
        if (body == nullptr || !math::try_subtract(body->state.position.x, from.x, delta.x)
            || !math::try_subtract(body->state.position.y, from.y, delta.y)
            || !math::try_length(delta, distance)
            || (nearest && distance >= *nearest)) continue;
        nearest = distance;
        result = member.object;
    }
    return result;
}

[[nodiscard]] std::vector<EntityId> live_members(const session_detail::LandSession& land, const std::vector<LiveUnit>& live,
    const std::size_t squad) {
    std::vector<EntityId> result;
    for (const auto& member : land.movement.members()) {
        if (member.squad != squad) continue;
        if (session_detail::land_live_unit(live, member.object) != nullptr) result.push_back(member.object);
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace

// WLAB-08: whether the unit is Force disabled at `tick`: the last scan that reached it (the stamp) is within the window. A
// command of tick t runs before that tick's scan, so the newest stamp it sees is from tick t - 1: the stock three-frame window
// refuses the Force-cancelled kinds for the three commands after the last scan and accepts the fourth.
bool TacticalSession::Impl::land_force_disabled(const EntityId unit, const std::uint64_t tick) const {
    const auto found = land->force_disable_stamps.find(unit);
    return found != land->force_disable_stamps.end() && tick >= found->second
        && tick - found->second <= land->content.force_disable_frames;
}

std::optional<std::uint64_t> TacticalSession::land_force_disable_stamp(const EntityId unit) const {
    if (!impl_->land) return std::nullopt;
    const auto found = impl_->land->force_disable_stamps.find(unit);
    return found != impl_->land->force_disable_stamps.end() ? std::optional(found->second) : std::nullopt;
}

// Combine the XML mode with research before binding the derived movement cap.
// No movement checkpoint field changes: restore uses the same slot and ledger.
math::Fixed TacticalSession::Impl::land_speed_bonus(const LiveUnit& unit) const {
    const auto bonus = unit.upgrade_bonuses[5];
    const auto* profile = unit.abilities ? abilities.find(unit.state.type_id) : nullptr;
    if (!profile) return bonus;
    const auto on = [&](AbilityKind kind) {
        const auto index = ability_slot(*profile, kind);
        return index && *index < unit.abilities->slots.size() && unit.abilities->slots[*index].active;
    };
    if (!on(AbilityKind::power_to_weapons) && !on(AbilityKind::spread_out)) return bonus;
    const auto one = math::Fixed::from_raw(math::Fixed::scale);
    math::Fixed factor, product, delta;
    if (!math::try_add(one, bonus, factor)
        || !math::try_multiply(factor, ability_factor(unit, AbilityModifier::speed), product)
        || !math::try_subtract(product, one, delta)) return bonus;
    return delta;
}

math::Fixed TacticalSession::Impl::land_speed_bonus(const LiveUnit& unit, const LiveUnit* burner,
    const std::span<const session_detail::LandOngoingEffect> effects,
    const std::vector<session_detail::LandShieldCrossing>* crossings) const {
    auto bonus = land_speed_bonus(unit);
    const auto one = math::Fixed::from_raw(math::Fixed::scale);
    const auto scaled = [&](const math::Fixed by) {
        math::Fixed factor, product, delta;
        if (!math::try_add(one, bonus, factor) || !math::try_multiply(factor, by, product)
            || !math::try_subtract(product, one, delta)) return bonus;
        return delta;
    };
    const auto& crossing = crossings ? *crossings : land->shield_crossings;
    const auto crossed = std::lower_bound(crossing.begin(), crossing.end(), unit.state.entity_id,
        [](const session_detail::LandShieldCrossing& row, const EntityId key) { return row.unit < key; });
    if (land->content.base_shield_speed.raw() != one.raw() && crossed != crossing.end() && crossed->unit == unit.state.entity_id)
        bonus = scaled(land->content.base_shield_speed);
    const auto* fire = burner ? land->burning(burner->state.entity_id, burner->state.type_id, effects) : nullptr;
    return fire ? scaled(fire->speed) : bonus;
}

// WLEN-46/47, LR11-41: an idle unit with the indigenous behaviour walks toward a random point: in its spawner's disc when it has
// one, else in the map box. A point nearer than 50 or farther than 400 units (60 and 150 while burning) is moved along the same
// direction to a random distance in that range. A team walks through its first member; a burning member of a larger squad stays
// with it: leaving the squad is not modelled yet.
void TacticalSession::Impl::land_indigenous_walk(std::vector<LiveUnit>& live, const EntityId unit, const bool can_stop,
    const bool burning) {
    using math::Fixed;
    const auto members = land->movement.members();
    const auto body = std::lower_bound(members.begin(), members.end(), unit,
        [](const auto& member, EntityId id) { return member.object < id; });
    if (body == members.end() || body->object != unit) return;
    const auto index = body->squad;
    if (burning ? land->movement.member_count(index) != 1
                : std::any_of(members.begin(), body, [&](const auto& member) { return member.squad == index; })) return;
    const auto& squad = land->movement.squads()[index];
    if (squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::yielded
        || squad.order == LandMoveOrder::recovering || land->searches.contains(squad.object)) return;
    const auto* self = session_detail::land_live_unit(live, unit);
    if (!self || (!burning && self->combat && self->combat->attack_target != invalid_entity_id)) return;
    CombatRandom random(setup.seed, completed_tick, unit, burning ? land_burning_slot : session_detail::land_indigenous_slot);
    const auto draw = [&](Fixed low, Fixed high) {
        Fixed width, offset, value;
        return math::try_subtract(high, low, width)
            && math::try_multiply(width, Fixed::from_raw(random.uniform(0, Fixed::scale)), offset)
            && math::try_add(low, offset, value) ? value : low;
    };
    // WLEN-46: every visit of the battle's first second walks.
    if (can_stop && completed_tick > session_detail::land_indigenous_interval
        && random.uniform(0, Fixed::scale) > Fixed::scale / 10) return;
    const auto nearest = Fixed::from_raw((burning ? 60LL : 50LL) * Fixed::scale); // code values
    const auto farthest = Fixed::from_raw((burning ? 150LL : 400LL) * Fixed::scale);
    const session_detail::LandIndigenousHome* home = nullptr;
    for (const auto& effect : land->ongoing_effects)
        if (const auto* row = std::get_if<session_detail::LandIndigenousHome>(&effect); row && row->unit == unit) home = row;
    math::Vec3 end{};
    if (home && home->leash > Fixed{}) {
        // WLEN-47: a uniform X offset, then a uniform Y offset within the circle's chord at that X.
        Fixed radius_squared, dx_squared, chord_squared, chord;
        const auto dx = draw(Fixed::from_raw(-home->leash.raw()), home->leash);
        if (!math::try_multiply(home->leash, home->leash, radius_squared) || !math::try_multiply(dx, dx, dx_squared)
            || !math::try_subtract(radius_squared, dx_squared, chord_squared)
            || !math::try_sqrt(std::max(chord_squared, Fixed{}), chord)) return;
        const auto dy = draw(Fixed::from_raw(-chord.raw()), chord);
        if (!math::try_add(home->home.x, dx, end.x) || !math::try_add(home->home.y, dy, end.y)) return;
        end.z = home->home.z;
    } else {
        const auto bounds = session_detail::land_walk_bounds(land->occupancy.terrain());
        end = {draw(bounds.min_x, bounds.max_x), draw(bounds.min_y, bounds.max_y), Fixed{}};
    }
    Fixed dx, dy, dz;
    if (!math::try_subtract(end.x, squad.position.x, dx) || !math::try_subtract(end.y, squad.position.y, dy)
        || !math::try_subtract(end.z, self->state.position.z, dz)) return;
    const auto distance = math::length(math::Vec3{dx, dy, dz});
    if (!distance || distance.value() <= Fixed{}) return;
    if (distance.value() < nearest || distance.value() > farthest) {
        Fixed factor, x, y;
        if (!math::try_divide(draw(nearest, farthest), distance.value(), factor) || !math::try_multiply(dx, factor, x)
            || !math::try_multiply(dy, factor, y) || !math::try_add(squad.position.x, x, end.x)
            || !math::try_add(squad.position.y, y, end.y)) return;
    }
    static_cast<void>(session_detail::send_land_squad(*land, live, index, {end.x, end.y}, completed_tick));
}

// WLEN-48: a body's start death explosion is one entry of its Death_Explosions list. One with the EXPLOSION behaviour sends every
// unit with the indigenous behaviour within 500 units of it to the point 550 units from it on the line through the unit (code
// values). A team moves through its first member.
void TacticalSession::Impl::land_explosion_flight(std::vector<LiveUnit>& live, const std::span<const UnitState> killed) {
    using math::Fixed;
    if (land->content.death_blasts.empty()) return;
    const auto reach = Fixed::from_raw(500LL * Fixed::scale), flight = Fixed::from_raw(550LL * Fixed::scale);
    for (const auto& dead : killed) {
        const auto blast = land->content.death_blasts.find(dead.type_id);
        if (blast == land->content.death_blasts.end() || blast->second.count == 0) continue;
        const auto& fleeing = blast->second.fleeing;
        if (fleeing.size() != blast->second.count) {
            CombatRandom random(setup.seed, completed_tick, dead.entity_id, session_detail::land_indigenous_slot);
            if (!std::binary_search(fleeing.begin(), fleeing.end(), random.uniform(0, blast->second.count - 1))) continue;
        }
        const auto members = land->movement.members();
        std::vector<bool> seen(land->movement.squads().size());
        std::vector<std::pair<std::size_t, math::Vec2>> orders;
        for (const auto& member : members) {
            if (seen[member.squad]) continue;
            seen[member.squad] = true;
            const auto* body = session_detail::land_live_unit(live, member.object);
            if (!body || (!land->content.wanderers.contains(body->state.type_id)
                    && !land->burning(member.object, body->state.type_id, land->ongoing_effects))) continue;
            Fixed dx, dy, dz;
            if (!math::try_subtract(body->state.position.x, dead.position.x, dx)
                || !math::try_subtract(body->state.position.y, dead.position.y, dy)
                || !math::try_subtract(body->state.position.z, dead.position.z, dz)
                || math::compare_squared_lengths(math::Vec3{dx, dy, dz}, math::Vec3{reach, {}, {}}) > 0) continue;
            const auto distance = math::length(math::Vec3{dx, dy, dz});
            Fixed factor, x, y;
            math::Vec2 end{};
            if (!distance || distance.value() <= Fixed{} || !math::try_divide(flight, distance.value(), factor)
                || !math::try_multiply(dx, factor, x) || !math::try_multiply(dy, factor, y)
                || !math::try_add(dead.position.x, x, end.x) || !math::try_add(dead.position.y, y, end.y)) continue;
            orders.emplace_back(member.squad, end);
        }
        for (const auto& [index, end] : orders)
            static_cast<void>(session_detail::send_land_squad(*land, live, index, end, completed_tick));
    }
}

void TacticalSession::Impl::refresh_land_mode(LiveUnit& unit, const std::vector<LiveUnit>& live) {
    refresh_damage_modes(unit);
    const auto members = land->movement.members();
    const auto squads = land->movement.squads();
    for (std::size_t i = 0; i < members.size(); ++i) {
        const auto& member = members[i];
        const auto& squad = squads[member.squad];
        if (member.object != unit.state.entity_id && squad.object != unit.state.entity_id) continue;
        const auto* body = session_detail::land_live_unit(live, member.object);
        const auto* root = session_detail::land_live_unit(live, squad.object);
        if (body && root) static_cast<void>(land->movement.set_speed_bonus(i,
            land_speed_bonus(*body, body, land->ongoing_effects),
            land_speed_bonus(*root, land->movement.member_count(member.squad) == 1 ? body : nullptr, land->ongoing_effects),
            land->rush_speed(member.object, body->state.type_id, land->ongoing_effects)));
        if (member.object == unit.state.entity_id) break;
    }
}

// WLAB-12..15, 37: the inputs the active abilities of a unit supply to the land contexts (see the declaration). A container's
// spread-out slot widens the spacing of its members' rows (WLAB-13); the multipliers are each unit's own.
std::optional<TacticalSession::LandAbilityInputs> TacticalSession::land_ability_inputs(const EntityId unit) const {
    if (!impl_->land) return std::nullopt;
    const auto& registry = std::as_const(impl_->registry);
    const auto held = [&](const EntityId id) -> std::pair<const UnitAbilityProfile*, const AbilityState*> {
        const auto found = impl_->handles.find(id);
        if (found == impl_->handles.end()) return {nullptr, nullptr};
        const auto* able = registry.try_get<Abilities>(found->second);
        const auto* profile = impl_->abilities.find(registry.get<Identity>(found->second).type_id);
        return {profile, able != nullptr ? &able->value : nullptr};
    };
    if (!impl_->handles.contains(unit)) return std::nullopt;
    LandAbilityInputs inputs;
    if (const auto [profile, state] = held(unit); profile != nullptr && state != nullptr) {
        inputs.speed = ability_multiplier(*profile, *state, AbilityModifier::speed);
        inputs.cause_damage = ability_multiplier(*profile, *state, AbilityModifier::cause_damage);
        inputs.take_damage = ability_multiplier(*profile, *state, AbilityModifier::take_damage);
        inputs.weapon_delay = ability_multiplier(*profile, *state, AbilityModifier::weapon_delay);
        for (std::size_t index = 0; index < state->slots.size() && index < profile->abilities.size(); ++index)
            if (state->slots[index].active && counts_for_mode(*profile, index) // AB-20: entries 0 and 1 only
                && profile->abilities[index].modifiers.allow_target_diminishing_firepower)
                inputs.allow_target_diminishing_firepower = profile->abilities[index].modifiers.allow_target_diminishing_firepower;
    }
    // The company container of a member is the squad object its movement member belongs to; a container is its own.
    const auto& land = *impl_->land;
    EntityId container = unit;
    const auto members = land.movement.members();
    const auto member = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object == unit; });
    if (member != members.end()) {
        const auto squads = land.movement.squads();
        if (member->squad < squads.size()) container = squads[member->squad].object;
    }
    if (land.content.spread_out_spacing) {
        if (const auto [profile, state] = held(container); profile != nullptr && state != nullptr) {
            const auto index = ability_slot(*profile, AbilityKind::spread_out);
            if (index && *index < state->slots.size() && state->slots[*index].active) inputs.spacing = *land.content.spread_out_spacing;
        }
    }
    return inputs;
}

// WLAB-16/17: the ability motion record of a live unit (see the declaration).
std::optional<TacticalSession::LandAbilityMotionView> TacticalSession::land_ability_motion(const EntityId unit) const {
    if (!impl_->land || !impl_->handles.contains(unit)) return std::nullopt;
    LandAbilityMotionView view;
    if (const auto found = impl_->land->ability_motion.find(unit); found != impl_->land->ability_motion.end()) {
        view.locomotor = found->second.locomotor; view.deployed = found->second.deploy != 0;
        view.jump_pending = found->second.jump_phase == 1; view.jump_point = found->second.jump_point;
        view.jump_phase = found->second.jump_phase; view.jump_position = found->second.jump_position;
        view.projectile = found->second.projectile;
    }
    return view;
}

std::optional<math::Vec3> session_detail::LandSession::builder_attachment(const UnitState& unit) const {
    const auto bound = content.builders.find(unit.type_id);
    const auto motion = ability_motion.find(unit.entity_id);
    if (bound == content.builders.end() || motion == ability_motion.end() || !motion->second.deploy
        || motion->second.jump_phase) return std::nullopt;
    const auto members = movement.members();
    const auto member = std::lower_bound(members.begin(), members.end(), unit.entity_id,
        [](const auto& row, EntityId id) { return row.object < id; });
    if (member == members.end() || member->object != unit.entity_id || !movement.builder_locked(member->squad)
        || member->state != LandWalkState::deployed || !member->gates.deployment_almost_finished
        || !member->gates.turret_aligned || member->speed != math::Fixed{}
        || member->deployment_frame.raw() != static_cast<std::int64_t>(bound->second.deploy.held_ticks) * math::Fixed::scale
        || unit.position.x != member->position.x || unit.position.y != member->position.y) return std::nullopt;
    const auto transform = math::to_matrix(unit.rotation, unit.position);
    if (!transform) return std::nullopt;
    const auto point = math::transform_point(transform.value(), bound->second.attachment);
    if (!point) return std::nullopt;
    return point.value();
}

std::optional<math::Vec3> TacticalSession::land_builder_attachment(const EntityId member) const {
    if (!impl_->land) return std::nullopt;
    const auto unit = unit_state(member);
    return unit ? impl_->land->builder_attachment(*unit) : std::nullopt;
}

// WLAB-08: the Force disabling scan. Every live carrier (a type with a Force-disabling row) reaches every live unit of ANY owner
// inside its radius, its own side included, that holds at least one Force-cancelled kind, and stamps it with this tick. The
// roster is the live units, so a dead unit or one inside a garrison host is skipped. Stamps older than the window are dropped
// first, so the saved map stays small. Serial: one pass over the carriers, then one over the units that hold such a kind.
void TacticalSession::Impl::land_force_disable_service(const std::vector<LiveUnit>& live) {
    auto& stamps = land->force_disable_stamps;
    const auto tick = completed_tick;
    const auto window = static_cast<std::uint64_t>(land->content.force_disable_frames);
    std::erase_if(stamps, [&](const auto& stamp) { return tick > stamp.second && tick - stamp.second > window; });
    const auto& rows = land->content.force_disablers;
    if (rows.empty()) return;
    // WLAB-16: movement already published the landing body. Sample the member's last
    // committed flight position before the jump service advances it again.
    const auto scan_position = [this](const LiveUnit& unit) -> const math::Vec3& {
        const auto found = land->ability_motion.find(unit.state.entity_id);
        if (found != land->ability_motion.end() && found->second.jump_phase >= 2) return found->second.jump_position;
        return unit.state.position;
    };
    struct Source { math::Vec3 position; math::Fixed range; };
    std::vector<Source> sources;
    for (const auto& unit : live) {
        const auto row = std::lower_bound(rows.begin(), rows.end(), unit.state.type_id,
            [](const auto& entry, const TypeId type) { return entry.type < type; });
        if (row != rows.end() && row->type == unit.state.type_id) sources.push_back({scan_position(unit), row->range});
    }
    if (sources.empty()) return;
    for (const auto& unit : live) {
        if (!unit.abilities) continue;
        const auto* profile = abilities.find(unit.state.type_id);
        if (profile == nullptr) continue;
        const bool casts = std::any_of(profile->abilities.begin(), profile->abilities.end(),
            [](const auto& ability) { return ability_kind_flags(ability.kind).force_cancelled; });
        const bool heals = std::any_of(profile->special.begin(), profile->special.end(),
            [](const auto& ability) { return ability.kind == SpecialAbilityKind::force_healing; });
        if (!casts && !heals) continue;
        const auto& position = scan_position(unit);
        for (const auto& source : sources) {
            math::Fixed dx, dy, distance;
            if (!math::try_subtract(position.x, source.position.x, dx)
                || !math::try_subtract(position.y, source.position.y, dy)
                || !math::try_length(math::Vec2{dx, dy}, distance)) continue;
            if (distance > source.range) continue;
            stamps[unit.state.entity_id] = tick;
            break;
        }
    }
}

// WLAB-71: the permanent weapon swap. A unit whose type has the ability available (a row with a permanent index) holds its
// current projectile index at Weapon_Index. Reading (DEV-23): the index is set when the unit is first seen and written again only
// when it differs, so a battle that never moves it saves nothing and no tick rewrites state; a SWAP_WEAPONS on the same unit is put
// back by the next tick. Team containers never carry it: a container is a squad object, not a weapon holder. Serial, one pass.
void TacticalSession::Impl::land_weapon_swap_service(const std::vector<LiveUnit>& live) {
    const auto& rows = land->content.weapon_swaps;
    if (std::none_of(rows.begin(), rows.end(), [](const auto& row) { return row.permanent.has_value(); })) return;
    const auto squads = land->movement.squads();
    for (const auto& unit : live) {
        const auto row = std::lower_bound(rows.begin(), rows.end(), unit.state.type_id,
            [](const auto& entry, const TypeId type) { return entry.type < type; });
        if (row == rows.end() || row->type != unit.state.type_id || !row->permanent) continue;
        if (!row->market_ability.empty() && setup.campaign && setup.campaign->market_abilities
            && !market_ability_available(&*setup.campaign->market_abilities, unit.state.owner, true, row->market_ability)) continue;
        if (std::any_of(squads.begin(), squads.end(), [&](const auto& squad) { return squad.object == unit.state.entity_id; })) continue;
        const auto found = land->ability_motion.find(unit.state.entity_id);
        const std::uint8_t current = found != land->ability_motion.end() ? found->second.projectile : std::uint8_t{0};
        if (current == *row->permanent) continue;
        auto& record = land->ability_motion[unit.state.entity_id];
        record.projectile = *row->permanent;
        if (record.idle()) land->ability_motion.erase(unit.state.entity_id);
    }
}

namespace {

// WST-03, WLAB-20, WAB-04/05: release the shared order target as well as each gun's
// opportunity. Switching on preserves an existing path, including a pending search.
void release_squad_target(session_detail::LandSession& land, std::vector<LiveUnit>& live,
    const std::size_t index, const bool on, const std::uint64_t tick, const bool brake = false,
    const std::optional<math::Vec3> face = std::nullopt) {
    const auto id = land.movement.squads()[index].object;
    auto* root = session_detail::land_live_unit(live, id);
    if (!root) return;
    if (!on) {
        session_detail::release_land_formation_member(land, id);
        land.searches.erase(id);
        // A squad that brakes slows down to a stop on its path (LC-29).
        const auto end = brake ? land.movement.brake(index) : std::nullopt;
        if (!end) static_cast<void>(land.movement.drop_order(index));
        else if (const auto request = land.requests.find(id); request != land.requests.end()) request->second.end = *end;
        static_cast<void>(land.movement.set_formation(index, 0, {}));
    }
    if (!on || root->state.order.kind == OrderKind::attack) {
        // WLAB-17: a manual deployment can stop an active hunter. Its stop
        // timestamps the clip even when Hunt is cancelled or expires later.
        const auto start = land.movement.builder_locked(index) ? root->state.order.issued_tick : tick;
        root->state.order = face ? Order{OrderKind::face, start, *face} : Order{OrderKind::stop, start};
    }
    land.combat_state.targets.at(id).first = invalid_entity_id;
    for (const auto& member : land.movement.members()) {
        if (member.squad != index) continue;
        auto* child = session_detail::land_live_unit(live, member.object);
        if (!child) continue;
        child->state.order = root->state.order;
        if (!child->combat) continue;
        child->combat->attack_target = invalid_entity_id;
        child->combat->attack_hardpoint = no_hardpoint;
        child->combat->direct = false;
        for (auto& weapon : child->combat->weapons) weapon.opportunity.target = invalid_entity_id;
    }
}

// General gate inputs. The payload-dependent checks run after resolving the physical carrier.
[[nodiscard]] AbilityGateInput gate_input(const session_detail::LandSession& land, const bool force_disabled,
    const UnitAbilityProfile& profile, const AbilityState& state, const AbilitySlot& slot, const EntityId entrant,
    const std::uint64_t tick) {
    AbilityGateInput input;
    input.force_disabled = force_disabled;
    input.abilities_cancelled = state.special.service_cancelled; // WLAB-06 (5): the manager's cancel flag
    input.recharging = !slot.active && tick < slot.ready_tick;   // WLAB-06 (7)
    // WLAB-06 (9): a transit state holds the locomotor: an entrant still walking into, or fading into, a garrison host.
    const auto entry = land.garrison_entries.find(entrant);
    input.locomotor_hold = entry != land.garrison_entries.end()
        && (entry->second.phase == session_detail::LandGarrisonPhase::moving
            || entry->second.phase == session_detail::LandGarrisonPhase::fading);
    input.movement_locked = ability_movement_disabled(profile, state); // WLAB-07
    return input;
}

} // namespace

// WLAB-03/06: publish the same activation gate that switch_unit checks at execution.
// The card reads physical slots, but boarding belongs to their commanded squad.
bool TacticalSession::Impl::land_member_ready(const LiveUnit& unit, const UnitAbilityProfile& profile,
    const std::size_t index, const std::uint64_t tick) const {
    const auto id = unit.state.entity_id;
    auto entrant = id;
    if (!land->garrison_entries.empty()) {
        const auto members = land->movement.members();
        const auto member = std::ranges::lower_bound(members, id, {}, &LandMovingMember::object);
        if (member != members.end() && member->object == id)
            entrant = land->movement.squads()[member->squad].object;
    }
    const auto input = gate_input(*land, land_force_disabled(id, tick), profile, *unit.abilities,
        unit.abilities->slots[index], entrant, tick);
    return land_ability_enabled(profile.abilities[index].kind, input, true, true) == AbilityRefusal::none;
}

// WAB-11 / WPR-22,51,57: commands and expiry precede combat and economy.
// Sample the committed sources only when writing a deadline. Neither a later
// purchase/loss nor a direct restore re-evaluates an outstanding countdown.
std::uint32_t TacticalSession::Impl::land_recharge(const std::vector<LiveUnit>& live, const LiveUnit& unit,
    const AbilityProfile& ability) const {
    if (!ability.recharge_frames || setup.campaign || setup.native_scene) return ability.recharge_frames;
    std::int64_t total = 0;
    for (const auto category : bonus_categories) {
        std::int64_t largest = 0;
        for (const auto& account : ledgers) {
            if (account.completed.empty() || !allied(account.player, unit.state.owner)) continue;
            for (const auto& held : account.completed) {
                const auto* upgrade = economy.upgrade(held.type);
                if (!upgrade || held.script_identity) continue;
                for (const auto& bonus : upgrade->bonuses) {
                    const auto value = bonus.ability_recharge.raw();
                    if (value >= 0 || bonus.stacking_category != category
                        || !std::binary_search(bonus.applicable.begin(), bonus.applicable.end(), unit.state.type_id)) continue;
                    const auto* holder = session_detail::land_live_unit(live, held.station);
                    if (!holder || (holder->durability && holder->durability->hull.raw() <= 0)
                        || holder->state.type_id == unit.state.type_id || !allied(account.player, holder->state.owner))
                        continue;
                    // WHE-55: zero is absent, even for an all-negative category.
                    if (!largest || value > largest) largest = value;
                }
            }
        }
        total += largest;
        if (total <= -math::Fixed::scale) break; // only reductions, already below the WHE-55 floor
    }
    return land_recharge_frames(ability, math::Fixed::from_raw(total));
}

// One ability command to its squads (WLAB-03). A refusal is a diagnostic per squad; the command stays in the replay record.
bool TacticalSession::Impl::land_ability_command(std::vector<LiveUnit>& live, const PlayerCommand& command,
    std::vector<core::Diagnostic>& diagnostics, const bool objects_off, std::vector<Projectile>& spawned,
    const EntityId only_unit) {
    // WLAB-77: a barrage order names a point; it routes as a point-targeted switch-on of the kind.
    AbilityPayload converted;
    const auto* payload = std::get_if<AbilityPayload>(&command.payload);
    if (payload == nullptr) {
        const auto* area = std::get_if<AreaAbilityPayload>(&command.payload);
        if (area == nullptr) return false;
        converted = AbilityPayload{area->ability, AbilityAction::activate, invalid_entity_id, 0xffffffffU, area->point};
        payload = &converted;
    }
    const auto tick = completed_tick;
    const auto& effects = land->content.ability_effects;
    // WLAB-15: what an effect may ask of the session. The self-damage is a hull loss that cannot kill: U-LAB-3 (whether the
    // retail hit can) is unverified, and a kill needs the death path, so the hull stops at the smallest positive value
    // (marked reading, DEV-19). It is miscellaneous damage with no armour, shield or damage-mode factor applied.
    struct World final : LandAbilityWorld {
        Impl& session;
        std::vector<LiveUnit>& units;
        bool block_damage;
        std::vector<Projectile>& pending;
        World(Impl& impl, std::vector<LiveUnit>& live, bool blocked, std::vector<Projectile>& output)
            : session(impl), units(live), block_damage(blocked), pending(output) {}
        // WLAB-16: the planar distance from the unit to the point.
        std::optional<math::Fixed> planar_distance(const EntityId id, const math::Vec3 point) const override {
            const auto* unit = session_detail::land_live_unit(units, id);
            math::Fixed dx, dy, distance;
            if (unit == nullptr || !math::try_subtract(point.x, unit->state.position.x, dx)
                || !math::try_subtract(point.y, unit->state.position.y, dy) || !math::try_length(math::Vec2{dx, dy}, distance))
                return std::nullopt;
            return distance;
        }
        // WLAB-16 (#7084): a unit that is flying or coming down takes no second jump (the effect refuses it first).
        [[nodiscard]] bool jump_in_flight(const EntityId id) const override {
            const auto found = session.land->ability_motion.find(id);
            return found != session.land->ability_motion.end() && found->second.jump_phase >= 2;
        }
        // WLAB-16: the jump is pending for the land movement (#7084); a type with a secondary locomotor switches to it.
        void request_jump(const EntityId id, const math::Vec3 point) override {
            const auto* unit = session_detail::land_live_unit(units, id);
            if (unit == nullptr || jump_in_flight(id)) return;
            auto& record = session.land->ability_motion[id];
            const auto& several = session.land->content.multi_locomotor_types;
            if (std::binary_search(several.begin(), several.end(), unit->state.type_id)) record.locomotor = 1;
            record.jump_phase = 1; record.jump_point = point; record.jump_frames = 0;
            record.jump_speed = math::Fixed{}; record.jump_position = math::Vec3{};
        }
        // WLAB-17: the unit's squad leaves its movement and ends on a stop order (a degenerate move), then the phase follows.
        void set_deployed(const EntityId id, const bool on) override {
            auto& land = *session.land;
            const auto members = land.movement.members();
            const auto member = std::find_if(members.begin(), members.end(), [&](const auto& row) { return row.object == id; });
            const auto squads = land.movement.squads();
            if (member != members.end() && member->squad < squads.size()) {
                const auto index = member->squad;
                const auto squad_id = squads[index].object;
                if (auto* squad = session_detail::land_live_unit(units, squad_id)) {
                    session_detail::release_land_formation_member(land, squad_id);
                    land.searches.erase(squad_id);
                    static_cast<void>(land.movement.drop_order(index));
                    static_cast<void>(land.movement.set_formation(index, 0, {}));
                    const auto* body = session_detail::land_live_unit(units, id);
                    if (!squads[index].has_formation && !squads[index].generic_team && body
                        && land.content.deployment_clip(body->state.type_id, on))
                        land.movement.begin_builder_transition(index, on);
                    squad->state.order = Order{};
                    squad->state.order.issued_tick = session.completed_tick;
                    squad->state.order.kind = OrderKind::stop;
                    for (const auto& other : members) {
                        if (other.squad != index) continue;
                        if (auto* child = session_detail::land_live_unit(units, other.object)) child->state.order = squad->state.order;
                    }
                }
            }
            auto& record = session.land->ability_motion[id];
            record.deploy = on ? 1 : 0;
            if (record.idle()) session.land->ability_motion.erase(id);
        }
        // WLAB-19: the toggle needs a type with more than one projectile type; the index lives in the unit's motion record.
        void swap_weapon(const EntityId id) override {
            const auto* unit = session_detail::land_live_unit(units, id);
            if (unit == nullptr) return;
            const auto& swaps = session.land->content.weapon_swaps;
            const auto row = std::lower_bound(swaps.begin(), swaps.end(), unit->state.type_id,
                [](const auto& entry, const TypeId type) { return entry.type < type; });
            if (row == swaps.end() || row->type != unit->state.type_id) return;
            auto& record = session.land->ability_motion[id];
            record.projectile = record.projectile == 0 ? 1 : 0;
            if (record.idle()) session.land->ability_motion.erase(id);
        }
        void damage_self(const EntityId id, const math::Fixed share) override {
            if (block_damage) return;
            auto* unit = session_detail::land_live_unit(units, id);
            const auto* health = unit != nullptr ? session.health_profile(*unit) : nullptr;
            if (unit == nullptr || health == nullptr || !unit->durability || unit->durability->hull.raw() <= 0) return;
            math::Fixed amount, after;
            if (!math::try_multiply(health->max_hull, share, amount) || amount.raw() <= 0) return;
            const auto before = unit->durability->hull;
            if (!math::try_subtract(before, amount, after) || after.raw() < 1) after = math::Fixed::from_raw(1);
            unit->durability->hull = after;
            session.track_damage(*unit, before, unit->durability->shields);
        }
        [[nodiscard]] std::optional<math::Vec3> projectile_position(const AbilityUse& use, const LiveUnit& source) const {
            if (use.kind == AbilityKind::fow_reveal_ping && use.position && use.target == invalid_entity_id) {
                auto point = *use.position;
                if (point == math::Vec3{}) return source.state.position; // WFP-02: the zero point uses the caster
                const auto height = session.land->occupancy.terrain().height_at(point.x, point.y);
                if (!height) return std::nullopt;
                point.z = *height;
                return point;
            }
            if (use.kind == AbilityKind::targeted_invulnerability && use.target != invalid_entity_id && !use.position) {
                const auto* target = session_detail::land_live_unit(units, use.target);
                if (target && target->durability && target->durability->hull.raw() > 0
                    && !session.land->garrison_hiding(use.target) && session.allied(source.state.owner, target->state.owner))
                    return target->state.position;
            }
            return std::nullopt;
        }
        [[nodiscard]] bool can_spawn_projectile(const AbilityUse& use) const override {
            const auto* source = session_detail::land_live_unit(units, use.unit);
            return source && session.durability.damage && session.next_projectile != std::numeric_limits<std::uint64_t>::max()
                && projectile_position(use, *source).has_value();
        }
        void spawn_projectile(const AbilityUse& use) override {
            const auto* source = session_detail::land_live_unit(units, use.unit);
            if (!source) return;
            if (const auto position = projectile_position(use, *source))
                session.construct_ability_projectiles(*source, use.kind, *use.ability->spawned, *position,
                    use.target, use.tick, session.next_projectile, pending);
        }
        [[nodiscard]] std::optional<std::size_t> squad_of(const EntityId unit) const {
            const auto& movement = session.land->movement;
            const auto members = movement.members();
            const auto member = std::lower_bound(members.begin(), members.end(), unit,
                [](const auto& row, const EntityId id) { return row.object < id; });
            if (member != members.end() && member->object == unit) return member->squad;
            const auto squads = movement.squads();
            const auto squad = std::find_if(squads.begin(), squads.end(), [unit](const auto& row) { return row.object == unit; });
            if (squad == squads.end()) return std::nullopt;
            return static_cast<std::size_t>(squad - squads.begin());
        }
        [[nodiscard]] const LiveUnit* channel_actor(const AbilityUse& use) const {
            if (use.kind == AbilityKind::force_sight && use.target == invalid_entity_id && !use.position)
                return session_detail::land_live_unit(units, use.unit);
            if (use.kind != AbilityKind::targeted_repair || use.target == invalid_entity_id || use.position) return nullptr;
            const auto squad = squad_of(use.unit);
            if (!squad) return nullptr;
            for (const auto& member : session.land->movement.members()) {
                if (member.squad != *squad) continue;
                const auto* actor = session_detail::land_live_unit(units, member.object);
                if (actor && actor->state.type_id == use.handler->land_channel->team_member) return actor;
            }
            return nullptr;
        }
        [[nodiscard]] const LiveUnit* repair_target(const AbilityUse& use, const LiveUnit& actor) const {
            const auto& channel = *use.handler->land_channel;
            const auto check = [&](const EntityId id) -> const LiveUnit* {
                const auto* target = session_detail::land_live_unit(units, id);
                if (!target || !target->durability || target->durability->hull.raw() <= 0
                    || session.land->garrison_hiding(id) || !session.allied(actor.state.owner, target->state.owner))
                    return nullptr;
                const auto* health = session.health_profile(*target);
                const auto* fighting = session.combat.find(target->state.type_id);
                if (!health || !fighting || target->durability->hull >= health->max_hull
                    || !special_type_matches(use.handler->filter, target->state.type_id, fighting->category_bits)) return nullptr;
                const auto distance = planar_distance(actor.state.entity_id, target->state.position);
                return distance && *distance >= channel.min_range && *distance <= channel.max_range ? target : nullptr;
            };
            if (const auto* target = check(use.target)) return target;
            if (const auto squad = squad_of(use.target); squad && session.land->movement.squads()[*squad].object == use.target)
                for (const auto& member : session.land->movement.members()) if (member.squad == *squad)
                    if (const auto* target = check(member.object)) return target;
            return nullptr;
        }
        [[nodiscard]] bool can_start_channel(const AbilityUse& use) const override {
            const auto expected = use.kind == AbilityKind::force_sight ? SpecialAbilityKind::force_sight : SpecialAbilityKind::repair;
            if (use.handler->kind != expected) return false;
            const auto* holder = session_detail::land_live_unit(units, use.unit);
            if (!holder || !holder->abilities || !use.handler->land_channel->windup_frames
                || std::any_of(holder->abilities->special.slots.begin(), holder->abilities->special.slots.end(),
                    [](const auto& slot) { return slot.context.has_value(); })) return false;
            const auto* actor = channel_actor(use);
            if (!actor || (actor->durability && actor->durability->hull.raw() <= 0)
                || session.land->garrison_hiding(actor->state.entity_id)) return false;
            return use.kind == AbilityKind::force_sight || repair_target(use, *actor);
        }
        void start_channel(const AbilityUse& use) override {
            auto* holder = session_detail::land_live_unit(units, use.unit);
            const auto& profile = *session.abilities.find(holder->state.type_id);
            const auto index = static_cast<std::size_t>(use.handler - profile.special.data());
            const auto& actor = *channel_actor(use);
            const auto* target = use.kind == AbilityKind::targeted_repair ? repair_target(use, actor) : nullptr;
            auto& channel = holder->abilities->special.slots[index];
            channel.context = SpecialActivationContext{actor.state.entity_id,
                target ? target->state.entity_id : invalid_entity_id, SpecialAbilityMode::ground};
            if (target) session_detail::face_target(*session.land, actor, *target);
            channel.enabled = false;
            channel.next_service_frame = use.tick + use.handler->land_channel->windup_frames;
            // WLAB-57: the recharge starts as the reveal begins, after the opening clip.
            if (use.kind == AbilityKind::force_sight)
                holder->abilities->slots[*ability_slot(profile, use.kind)].ready_tick += use.handler->land_channel->windup_frames;
            if (const auto squad_index = squad_of(actor.state.entity_id)) {
                auto& land = *session.land;
                const auto root = land.movement.squads()[*squad_index].object;
                session_detail::release_land_formation_member(land, root);
                land.searches.erase(root);
                static_cast<void>(land.movement.drop_order(*squad_index));
                const Order stop{OrderKind::stop, use.tick};
                if (auto* squad = session_detail::land_live_unit(units, root)) squad->state.order = stop;
                for (const auto& member : land.movement.members()) if (member.squad == *squad_index)
                    if (auto* body = session_detail::land_live_unit(units, member.object)) body->state.order = stop;
            }
        }
    } world{*this, live, objects_off, spawned};
    const auto kind = payload->ability;
    const auto& flags = ability_kind_flags(kind);
    const bool targeted = payload->target != invalid_entity_id || payload->position.has_value();

    const auto* const order = payload;
    // One unit's switch (WLAB-02 .. WLAB-11, WLAB-77). `team_check` makes the gate recurse over the container's members.
    const auto switch_unit = [&](LiveUnit& unit, const std::size_t squad_index, const std::vector<EntityId>* team_check,
        const bool independent = false) -> Outcome {
        // A squad has no body: a hostile target that names one means its nearest member, as an attack order does (FO-04).
        // MAXIMUM_FIREPOWER takes any target, but a named handler tests its body.
        AbilityPayload aimed = *order;
        if (aimed.target != invalid_entity_id && (kind == AbilityKind::maximum_firepower
                || land_ability_target_rule(kind).relation == AbilityTargetRelation::hostile))
            aimed.target = land_nearest_member(*land, live, aimed.target, unit.state.position);
        const auto* payload = &aimed;
        const auto* profile = unit.abilities ? abilities.find(unit.state.type_id) : nullptr;
        // A missing slot is past every list (an optional here trips gcc 14 -Wmaybe-uninitialized).
        constexpr auto no_slot = static_cast<std::size_t>(-1);
        const auto index = profile ? ability_slot(*profile, kind).value_or(no_slot) : no_slot;
        const auto occupied = [&](EntityId object) {
            return std::any_of(land->ongoing_effects.begin(), land->ongoing_effects.end(), [&](const auto& entry) {
                const auto* theft = std::get_if<session_detail::LandVehicleTheft>(&entry);
                return theft && (theft->thief == object || (kind == AbilityKind::eject_vehicle_thief && theft->vehicle == object));
            });
        };
        if (occupied(unit.state.entity_id) != (kind == AbilityKind::eject_vehicle_thief)) return {Why::admit_refused};
        // WLAB-02: a kind outside 1 to 75, and a unit without the ability, are refused.
        if (index == no_slot || ability_vocabulary_index(kind) == 0) return {Why::not_held, AbilityRefusal::none};
        const auto& ability = profile->abilities[index];
        auto& slot = unit.abilities->slots[index];
        const bool cloak = kind == AbilityKind::stealth || kind == AbilityKind::force_cloak;
        if ((cloak || kind == AbilityKind::power_to_weapons) && targeted) return {Why::bad_target, AbilityRefusal::none};
        if (independent && kind == AbilityKind::deploy && payload->action == AbilityAction::activate
            && land->content.fire_deployments.contains(unit.state.type_id)
            && !land->content.deployment_clip(unit.state.type_id, true)) return {Why::admit_refused, AbilityRefusal::none};
        if (independent && (kind == AbilityKind::deploy || kind == AbilityKind::jet_pack)
            && land->content.deployment_clip(unit.state.type_id, true)
            && (payload->action == AbilityAction::activate || payload->action == AbilityAction::deactivate)) {
            const auto id = unit.state.entity_id;
            const auto record = land->ability_motion.find(id);
            // Refuse before touching the slot, modal record, child or order. A cancelled
            // entry takes a fresh exit clock. Re-entry waits for that exit to finish.
            if (kind == AbilityKind::deploy && (ability.expiration_frames || unit.state.owner != command.key.player_id
                || (land->content.builders.contains(unit.state.type_id) && session_detail::builder_has_child(pads, id))
                || (record != land->ability_motion.end() && record->second.jump_phase)))
                return {Why::builder_busy, AbilityRefusal::none};
            if (payload->action == AbilityAction::activate) {
                const auto members = land->movement.members();
                const auto member = std::lower_bound(members.begin(), members.end(), id,
                    [](const auto& row, EntityId key) { return row.object < key; });
                if (member == members.end() || member->object != id || member->gates.animation_prevents_movement)
                    return {Why::builder_busy, AbilityRefusal::none};
            }
        }
        switch (payload->action) {
        case AbilityAction::autofire_on:
        case AbilityAction::autofire_off:
            if (!ability.supports_autofire) return {Why::no_autofire, AbilityRefusal::none};
            slot.autofire = payload->action == AbilityAction::autofire_on;
            return {};
        case AbilityAction::deactivate: {
            // WLAB-02: a switch-off never needs the gate. An instant kind never stays on, so it is never on to switch off.
            if (kind == AbilityKind::barrage && !slot.active && slot.position) {
                const auto& squad = land->movement.squads()[squad_index];
                land->searches.erase(squad.object);
                // LC-31/WLAB-35: cancelling a point releases its gun. A pivot already
                // admitted finishes, but an approach or a pivot still waiting ends.
                // The facing order permits another turn until an explicit Stop. One given
                // before the cancellation stays in force.
                const bool single = independent && land->movement.single_body(squad_index);
                auto* root = single ? session_detail::land_live_unit(live, squad.object) : nullptr;
                bool keep_turn = false;
                if (root && root->state.order.kind == OrderKind::face) {
                    // A moving foot starts the order clock at the mark. For a
                    // walker the clip alone confirms the pivot has opened.
                    const auto members = land->movement.members();
                    const auto body = std::ranges::lower_bound(members, unit.state.entity_id, {}, &LandMovingMember::object);
                    if (body != members.end() && body->object == unit.state.entity_id
                        && squad.order == LandMoveOrder::idle && squad.turning && tick > squad.following_start) {
                        const auto& walker = body->walker;
                        keep_turn = walker.pivot.clip
                            || (!walker.pivot_ticks[0] && !walker.variant && body->speed == math::Fixed{});
                    }
                }
                if (!keep_turn) static_cast<void>(land->movement.drop_order(squad_index));
                slot.position.reset();
                return {};
            }
            if (!slot.active) return {Why::not_on, AbilityRefusal::none};
            const auto changed = deactivate_ability(ability, slot, tick, AbilityEndCause::switched_off,
                land_recharge(live, unit, ability));
            if (!changed.changed) return {Why::not_on, AbilityRefusal::none};
            if (kind == AbilityKind::barrage) slot.position.reset();
            if (kind == AbilityKind::maximum_firepower) slot.target = invalid_entity_id;
            // WLAB-31: a switch-off before the time limit ends the cloak with the 0.3 s fade.
            if (cloak) {
                clear_stealth(unit);
                land->quick_reveals.insert(unit.state.entity_id);
            }
            if (kind == AbilityKind::power_to_weapons || kind == AbilityKind::spread_out) refresh_land_mode(unit, live);
            if (const auto* effect = effects ? effects->find(kind) : nullptr)
                effect->switched(AbilityUse{unit.state.entity_id, kind, tick, payload->target, payload->position, nullptr, &ability, &world}, false);
            return {};
        }
        case AbilityAction::activate: break;
        }
        // WLAB-78 / LR7-06. A special target must share the same active pair.
        if (const auto* pair = land->duel(payload->target); pair && pair != land->duel(unit.state.entity_id))
            return {Why::bad_target, AbilityRefusal::none};
        if (land->duel(unit.state.entity_id) && kind == AbilityKind::jet_pack)
            return {Why::bad_target, AbilityRefusal::none};
        // WLAB-02: a live slot cannot start a second countdown.
        if (slot.active) return {Why::already_on, AbilityRefusal::none};
        // WLAB-10: a kind with no unit-level branch fails a no-target switch; only a targeted order reaches its handler.
        if (flags.route == AbilityRoute::targeted_only && !targeted) return {Why::no_target_branch, AbilityRefusal::none};
        if (kind == AbilityKind::maximum_firepower && !ability.gui_activated_ability_name.empty()
            && payload->target == invalid_entity_id) return {Why::bad_target, AbilityRefusal::none};
        // WLAB-06, WLAB-07: the enabled gate, with its recursion over a team container's members.
        // Admission belongs to the commanded squad even when a member performs the switch.
        auto input = gate_input(*land, land_force_disabled(unit.state.entity_id, tick), *profile, *unit.abilities, slot,
            land->movement.squads()[squad_index].object, tick);
        using session_detail::LandCharge;
        using session_detail::ChargeTrigger;
        auto& pending = land->ongoing_effects;
        const auto caster = unit.state.entity_id;
        const auto owner = unit.state.owner;
        if (kind == AbilityKind::place_remote_bomb || kind == AbilityKind::detonate_remote_bomb) {
            if (ability.land_payload) input.remote_bomb_cap = ability.land_payload->limit;
            bool armed = false;
            for (const auto& item : pending) {
                const auto* charge = std::get_if<LandCharge>(&item);
                if (!charge || charge->owner != owner) continue;
                if (charge->winding() && charge->kind == AbilityKind::place_remote_bomb) ++input.remote_bombs;
                if (charge->trigger != ChargeTrigger::remote) continue;
                ++input.remote_bombs;
                armed |= charge->armed <= tick;
            }
            const auto thrown = thrown_remote_bombs(owner);
            input.remote_bombs += thrown;
            armed |= thrown != 0;
            if (kind == AbilityKind::detonate_remote_bomb && !armed) return {Why::admit_refused, AbilityRefusal::none};
        }
        if (kind == AbilityKind::deploy_troopers || kind == AbilityKind::summon) {
            if (!ability.land_payload || std::none_of(land->content.companies.begin(), land->content.companies.end(),
                    [&](const auto& binding) { return binding.type == ability.land_payload->object; }))
                return {Why::admit_refused, AbilityRefusal::none};
            input.summon_ready = true;
            input.deploy_troopers_ready = land->can_deploy(caster, ability.land_payload->count);
            for (const auto& item : pending) {
                if (const auto* summon = std::get_if<session_detail::LandSummon>(&item); summon && summon->caster == caster)
                    input.summon_ready = false;
                if (const auto* charge = std::get_if<LandCharge>(&item); charge && charge->caster == caster && charge->kind == kind)
                    return {Why::admit_refused, AbilityRefusal::none};
            }
        }
        // WLAB-07: the animation can still hold movement after the modal slot cleared.
        if ((kind == AbilityKind::hunt || kind == AbilityKind::lure) && land->movement.builder_locked(squad_index)) input.movement_locked = true;
        if (team_check != nullptr) {
            for (const auto member_id : *team_check) {
                const auto* member = session_detail::land_live_unit(live, member_id);
                if (member == nullptr) continue;
                const auto* member_profile = member->abilities ? abilities.find(member->state.type_id) : nullptr;
                AbilityGateInput member_input;
                if (member_profile != nullptr) {
                    // The member's own state when it holds the kind, else its general state.
                    const auto member_index = ability_slot(*member_profile, kind);
                    static const AbilitySlot idle{};
                    member_input = gate_input(*land, land_force_disabled(member_id, tick), *member_profile, *member->abilities,
                        member_index ? member->abilities->slots[*member_index] : idle, member_id, tick);
                } else {
                    member_input.force_disabled = land_force_disabled(member_id, tick);
                }
                if (land_ability_enabled(kind, member_input, true, true) != AbilityRefusal::none) {
                    input.team_member_fails = true;
                    break;
                }
            }
        }
        if (const auto refusal = land_ability_enabled(kind, input, true, true); refusal != AbilityRefusal::none)
            return {Why::gate, refusal};
        // WLAB-11: the kinds that look their nested handler up by GUI_Activated_Ability_Name and apply it with no target.
        const SpecialAbilityProfile* handler = nullptr;
        const auto* effect = effects ? effects->find(kind) : nullptr;
        const bool attack_kind = effect && effect->named_attack();
        const auto* attack = attack_kind ? land->content.attack(unit.state.type_id, kind) : nullptr;
        if (attack_kind) {
            if (!attack || attack->name.empty() || (kind != AbilityKind::area_effect_stun
                && !core::iequals(attack->name, ability.gui_activated_ability_name)))
                return {Why::no_handler, AbilityRefusal::none};
            if (land->held_by_attack(unit.state.entity_id) || (!flags.targeted && targeted))
                return {Why::admit_refused, AbilityRefusal::none};
        } else if (kind == AbilityKind::shield_flare && ability.shield_flare) {
            // WLAB-11: the loader bound the GUI name. Apply requires positive shields.
            if (targeted || !unit.durability || unit.durability->shields.raw() <= 0)
                return {Why::admit_refused, AbilityRefusal::none};
        } else if (cloak || kind == AbilityKind::targeted_repair || (flags.route == AbilityRoute::handler_by_name
            && !(kind == AbilityKind::force_confuse && land->content.confusion.contains(unit.state.type_id)))) {
            const auto found = std::find_if(profile->special.begin(), profile->special.end(),
                [&](const auto& special) { return core::iequals(special.name, ability.gui_activated_ability_name); });
            if (ability.gui_activated_ability_name.empty() || found == profile->special.end()) return {Why::no_handler, AbilityRefusal::none};
            if (cloak && (found->kind != SpecialAbilityKind::stealth || found->style != SpecialActivationStyle::user_input
                || !ability.expiration_frames || !ordinary_handler_ready(unit, ability, named_ability_locks, SpecialAbilityKind::stealth)))
                return {Why::no_handler, AbilityRefusal::none};
            handler = &*found;
        }
        // The effect of the kind. Without one the kind does nothing yet, so the switch fails closed.
        if (effect == nullptr) return {Why::no_effect, AbilityRefusal::none};
        math::Vec3 summon_point{};
        const auto* carrier = kind == AbilityKind::barrage && unit.combat ? combat.find(unit.state.type_id) : nullptr;
        const bool point_gun = carrier && payload->position && std::any_of(carrier->weapons.begin(), carrier->weapons.end(),
            [](const auto& weapon) { return weapon.barrage_shot.has_value(); });
        bool approach = false;
        // WLAB-77: a targeted order is range-checked through the ability's context, with the holder's weapon range.
        if (targeted && !effect->controls_units()) {
            const auto rule = effect->target_rule();
            math::Vec3 aim = payload->position.value_or(math::Vec3{});
            math::Fixed target_radius{};
            if (payload->target != invalid_entity_id) {
                const auto* target = session_detail::land_live_unit(live, payload->target);
                if (target == nullptr) return {Why::target_gone, AbilityRefusal::none};
                target_radius = detail::type_soft_radius(combat, &motion, target->state.type_id);
                const bool hostile = is_hostile_to(unit.state.owner, target->state.owner);
                if (!rule.object || (rule.relation == AbilityTargetRelation::hostile && !hostile)
                    || (rule.relation == AbilityTargetRelation::friendly && hostile)) return {Why::bad_target, AbilityRefusal::none};
                if (ability.land_payload && ability.land_payload->categories) {
                    const auto* victim = combat.find(target->state.type_id);
                    if (!victim || !(victim->category_bits & ability.land_payload->categories))
                        return {Why::bad_target, AbilityRefusal::none};
                }
                if (kind == AbilityKind::maximum_firepower && !ability.gui_activated_ability_name.empty()) {
                    const auto named = std::find_if(profile->special.begin(), profile->special.end(), [&](const auto& nested) {
                        return nested.kind == SpecialAbilityKind::maximum_firepower
                            && core::iequals(nested.name, ability.gui_activated_ability_name);
                    });
                    const auto* body = combat.find(target->state.type_id);
                    if (named == profile->special.end() || !hostile || !body
                        || !special_type_matches(named->filter, target->state.type_id, body->category_bits))
                        return {Why::bad_target, AbilityRefusal::none};
                }
                aim = target->state.position;
                if (kind == AbilityKind::summon) {
                    if (!target->durability || occupied(payload->target) || target->durability->hull.raw() <= 0)
                        return {Why::bad_target, AbilityRefusal::none};
                    summon_point = aim;
                }
            } else if (!rule.point) return {Why::bad_target, AbilityRefusal::none};
            math::Fixed dx, dy, distance;
            if (!math::try_subtract(aim.x, unit.state.position.x, dx) || !math::try_subtract(aim.y, unit.state.position.y, dy)
                || !math::try_length(math::Vec2{dx, dy}, distance)) return {Why::too_far, AbilityRefusal::none};
            const auto* fighting = combat.find(unit.state.type_id);
            if (kind == AbilityKind::barrage && fighting && distance < fighting->min_attack_distance)
                return {Why::too_close, AbilityRefusal::none};
            const auto weapon_max = point_gun ? targeting_range(unit).value_or(weapon_range_limit(fighting))
                                              : weapon_range_limit(fighting);
            auto range = attack ? attack->range : effect->range();
            if (ability.land_payload) range = {ability.land_payload->min_range, ability.land_payload->max_range};
            const bool mines = kind == AbilityKind::proximity_mines && ability.land_payload;
            if (mines) target_radius = land_mark_reach(*ability.land_payload, dx, distance);
            switch (land_ability_range(range, true, distance, weapon_max, target_radius)) {
            case AbilityRange::in_range: break;
            case AbilityRange::too_far:
                // WLAB-70: the squad walks into range first.
                if (mines && ability.land_payload->max_range > math::Fixed{}
                    && land->movement.squads()[squad_index].speed_limit() > math::Fixed{}) {
                    approach = true;
                    break;
                }
                // WLAB-35. A mobile gun can approach its stationary mark. An
                // explicit ability limit still constrains where it can be placed.
                if (!point_gun || !independent || !land->movement.single_body(squad_index)
                    || land->movement.squads()[squad_index].speed_limit() <= math::Fixed{}
                    || weapon_max <= math::Fixed{} || (range.activation_max && *range.activation_max > math::Fixed{}))
                    return {Why::too_far, AbilityRefusal::none};
                approach = true;
                break;
            case AbilityRange::too_close: return {Why::too_close, AbilityRefusal::none};
            }
        }
        if (attack && (kind == AbilityKind::force_lightning || kind == AbilityKind::flame_thrower
            || kind == AbilityKind::berserker || kind == AbilityKind::infection || kind == AbilityKind::saber_throw)) {
            const auto* victim = session_detail::land_live_unit(live, payload->target);
            if (!victim || !victim->durability) return {Why::bad_target, AbilityRefusal::none};
            const auto* target_profile = combat.find(victim->state.type_id);
            if (kind != AbilityKind::saber_throw
                && !special_type_matches(attack->filter, victim->state.type_id, target_profile ? target_profile->category_bits : 0))
                return {Why::bad_target, AbilityRefusal::none};
        }
        if (effect->controls_units() && !land_control_admit(live, unit, *payload, command.key.sequence)) return {Why::admit_refused};
        if (kind == AbilityKind::tactical_bribe && !land_bribe_payable(live, unit, payload->target)) {
            // WLAB-69: the order stands. land_bribe_retry asks again on every tick, and each refusal requests the fail sound.
            // The autofire pass also asks on every tick, which the original does not (WLAB-80), so its refusals are silent.
            const bool standing = slot.target == payload->target;
            if (only_unit != invalid_entity_id && !standing) return {Why::admit_refused};
            land->cue(LandAbilityCue::Moment::refused, kind, tick, unit, unit, payload->target);
            if (!standing) release_squad_target(*land, live, squad_index, false, tick);
            slot.target = payload->target;
            return {};
        }
        if (attack && kind == AbilityKind::force_telekinesis) {
            const auto* victim = session_detail::land_live_unit(live, payload->target);
            const auto& eligible = land->content.telekinesis_targets;
            if (!victim || !victim->durability || !attack->interval || land->held_by_attack(payload->target)
                || !std::binary_search(eligible.begin(), eligible.end(), victim->state.type_id))
                return {Why::bad_target, AbilityRefusal::none};
            const auto* target_profile = combat.find(victim->state.type_id);
            if (!special_type_matches(attack->filter, victim->state.type_id, target_profile ? target_profile->category_bits : 0))
                return {Why::bad_target, AbilityRefusal::none};
            CombatRandom roll(setup.seed, tick, unit.state.entity_id, land_attack_activation_slot);
            if (roll.uniform(0, static_cast<std::uint32_t>(math::Fixed::scale - 1)) >= attack->chance.raw())
                return {Why::admit_refused, AbilityRefusal::none};
        }
        const AbilityUse use{unit.state.entity_id, kind, tick, payload->target, payload->position, handler, &ability, &world};
        if (!effect->admit(use)) return {Why::admit_refused, AbilityRefusal::none};
        // WLAB-40/41: the throw must be able to reach its target, from the unit's own position.
        const bool throws = thrown_bomb_kind(kind) && ability.spawned && ability.spawned->flight && ability.land_payload;
        if (throws) {
            const auto* target = session_detail::land_live_unit(live, payload->target);
            if (!target) return {Why::target_gone, AbilityRefusal::none};
            auto aim = target->state.position;
            // The remote bomb's order looks at the height-adjusted target, the sticky bomb's at its base.
            const auto* body = kind == AbilityKind::place_remote_bomb ? combat.find(target->state.type_id) : nullptr;
            if ((body && !math::try_add(aim.z, body->ranged_target_z_adjust, aim.z))
                || !detail::grenade_lob(*ability.spawned->flight, ability.spawned->speed, unit.state.position, aim))
                return {Why::admit_refused, AbilityRefusal::none};
        }
        // WLAB-41: a second throw at a ticking charge succeeds without starting another timer.
        if (kind == AbilityKind::sticky_bomb || kind == AbilityKind::summon) {
            for (const auto& item : pending) {
                const auto* placed = std::get_if<LandCharge>(&item);
                if (!placed || placed->host != payload->target) continue;
                if (placed->kind == AbilityKind::summon) return {Why::target_gone, AbilityRefusal::none};
                if (kind == AbilityKind::sticky_bomb && placed->kind == kind) return {};
            }
            if (kind == AbilityKind::sticky_bomb && std::any_of(ability_spawns.begin(), ability_spawns.end(), [&](const auto& spawn) {
                    if (spawn.kind != kind || spawn.detonated) return false;
                    const auto bomb = std::lower_bound(projectiles.begin(), projectiles.end(), spawn.id,
                        [](const auto& entry, const std::uint64_t id) { return entry.id < id; });
                    return bomb != projectiles.end() && bomb->id == spawn.id && bomb->target == payload->target;
                })) return {};
        }
        // The shared timers (WAB-03, WAB-05): the countdown starts, and WLAB-05: an instant kind never stays on.
        const auto gate = cloak ? ability_gate(unit, tick) : AbilityGate{};
        if (approach && kind == AbilityKind::proximity_mines) {
            // WLAB-70: the point waits in the slot and the ability stays ready. The chase plan walks the squad and lays in reach.
            if (!ability_ready(ability, slot, gate, tick)) return {Why::not_ready, AbilityRefusal::none};
            if (slot.position == payload->position) return {}; // already on its way there
            slot.position = payload->position;
            release_squad_target(*land, live, squad_index, false, tick);
            return {};
        }
        if (point_gun) {
            if (!ability_ready(ability, slot, gate, tick)) return {Why::not_ready, AbilityRefusal::none};
            // A pending point survives the pivot and weapon delay. Only a
            // successful shot at this point starts the timed mode.
            const auto bodies = land->movement.members();
            const auto body = std::lower_bound(bodies.begin(), bodies.end(), unit.state.entity_id,
                [](const auto& member, EntityId id) { return member.object < id; });
            const bool vehicle = body != bodies.end() && body->object == unit.state.entity_id
                && body->source.kind == units::LandObjectKind::vehicle;
            if (approach && !vehicle) return {Why::too_far, AbilityRefusal::none};
            slot.position = payload->position;
            if (vehicle) {
                // LC-31: the order to face the point permits a later turn after expiry.
                // An explicit Stop replaces it, whether or not a shot has launched.
                const bool single = independent && land->movement.single_body(squad_index);
                release_squad_target(*land, live, squad_index, false, tick, false, single ? slot.position : std::nullopt);
                if (approach) return {}; // LC-29 plans the walk from the pending point.
                static_cast<void>(land->movement.turn_in_place(squad_index, {slot.position->x, slot.position->y},
                    session_detail::land_barrage_yaw(*carrier)));
            }
            return {};
        }
        if (!activate_ability(ability, slot, gate, tick).changed) return {Why::not_ready, AbilityRefusal::none};
        if (kind == AbilityKind::barrage) slot.position = payload->position;
        if (kind == AbilityKind::tactical_bribe) slot.target = invalid_entity_id; // paid: the order is carried out
        if (kind == AbilityKind::maximum_firepower) slot.target = order->target; // a squad stays the aim when a member dies
        if (ability.recharge_at_activation) slot.ready_tick = tick + land_recharge(live, unit, ability);
        switch (ability_timer(kind, ability.expiration_frames != 0)) {
        case AbilityTimer::none: break; // DEPLOY and SWAP_WEAPONS run no timer
        case AbilityTimer::expiration: break;
        case AbilityTimer::recharge_at_switch:
            slot.active = false;
            slot.expires_tick = 0;
            slot.ready_tick = tick + land_recharge(live, unit, ability);
            break;
        }
        if (kind == AbilityKind::detonate_remote_bomb) {
            for (auto& item : pending) {
                auto* charge = std::get_if<LandCharge>(&item);
                if (!charge || charge->owner != owner || charge->trigger != ChargeTrigger::remote || charge->armed > tick) continue;
                charge->trigger = ChargeTrigger::timer;
                charge->deadline = tick;
            }
            // WLAB-39: every one of the player's bombs, also one still in the air. A bomb on a garrisoned host waits.
            for (auto& spawn : ability_spawns) {
                if (spawn.kind != AbilityKind::place_remote_bomb || spawn.owner != owner || spawn.detonated) continue;
                const auto bomb = std::lower_bound(projectiles.begin(), projectiles.end(), spawn.id,
                    [](const auto& entry, const std::uint64_t id) { return entry.id < id; });
                if (bomb == projectiles.end() || bomb->id != spawn.id
                    || (bomb->locked && bomb->target != invalid_entity_id && land->garrison_hiding(bomb->target))) continue;
                spawn.due = tick;
            }
        } else if (kind == AbilityKind::deploy_troopers && ability.land_payload && ability.land_payload->ropes
            && std::any_of(land->content.companies.begin(), land->content.companies.end(), [&](const auto& company) {
                return company.type == ability.land_payload->object && company.members.size() == 9;
            })) {
            pending.emplace_back(LandTroopDrop{caster, {}, ability.land_payload->object, tick});
        } else if (kind == AbilityKind::untargeted_sticky_bomb && ability.spawned) {
            // WLAB-25/26: the bomb is an object that stays where it was dropped; its countdown outlives the unit.
            construct_ability_projectiles(unit, kind, *ability.spawned, unit.state.position, invalid_entity_id, tick,
                next_projectile, spawned);
        } else if (kind == AbilityKind::proximity_mines && ability.land_payload) {
            // WLAB-70: each mine draws an angle and a signed distance from the marker. The bodies appear at the end of the tick.
            const auto& data = *ability.land_payload;
            const auto marker = payload->position.value_or(unit.state.position);
            slot.position.reset(); // the order is carried out, also one that waited for its range
            const auto reach = std::min<std::int64_t>(std::abs(data.scatter.raw()), std::numeric_limits<std::uint32_t>::max() / 2);
            CombatRandom random(setup.seed, tick, caster, land_mine_scatter_slot);
            for (std::uint32_t n = 0; n < data.count; ++n) {
                const auto turn = math::sin_cos_turn(math::Fixed::from_raw(
                    random.uniform(0, static_cast<std::uint32_t>(math::Fixed::scale - 1))));
                const auto offset = math::Fixed::from_raw(
                    static_cast<std::int64_t>(random.uniform(0, static_cast<std::uint32_t>(2 * reach))) - reach);
                auto point = marker;
                math::Fixed dx, dy;
                if (!math::try_multiply(turn.cosine, offset, dx) || !math::try_multiply(turn.sine, offset, dy)
                    || !math::try_add(marker.x, dx, point.x) || !math::try_add(marker.y, dy, point.y)) point = marker;
                pending.emplace_back(LandCharge{owner, unit.state.type_id, invalid_entity_id, point, ChargeTrigger::proximity,
                    tick, tick + 1 + data.delay, 0, data.trigger_radius, kind, caster});
            }
            release_squad_target(*land, live, squad_index, false, tick, true);
        } else if (ability.land_payload && kind != AbilityKind::self_destruct) {
            const auto& data = *ability.land_payload;
            // UNVERIFIED: throw frames delay arming.
            const auto armed = tick + data.delay;
            LandCharge charge{owner, unit.state.type_id, payload->target, payload->position.value_or(unit.state.position),
                ChargeTrigger::timer, tick, armed, armed + data.fuse, {}, kind, caster};
            if (kind == AbilityKind::summon) {
                charge.point = summon_point;
                release_squad_target(*land, live, squad_index, false, tick);
            } else if (charge.host) charge.point = {};
            if (throws) {
                // WLAB-66: the bomb leaves the hand at the toss frame; its fuse starts there.
                charge.trigger = ChargeTrigger::toss;
                charge.deadline = armed;
            } else if (kind == AbilityKind::place_remote_bomb) {
                charge.trigger = ChargeTrigger::remote;
                charge.deadline = 0;
            }
            pending.emplace_back(charge);
        }
        if (attack && (kind == AbilityKind::flame_thrower || kind == AbilityKind::berserker))
            land->ongoing_effects.emplace_back(session_detail::LandAreaAttack{
                unit.state.entity_id, payload->target, tick, kind});
        if (attack && kind == AbilityKind::berserker) {
            const auto& squad = land->movement.squads()[squad_index];
            const auto id = squad.object;
            const auto* target = session_detail::land_live_unit(live, payload->target);
            auto request = land->requests.find(id);
            if (target && request != land->requests.end()) {
                session_detail::release_land_formation_member(*land, id);
                land->searches.erase(id);
                static_cast<void>(land->movement.drop_order(squad_index));
                static_cast<void>(land->movement.set_formation(squad_index, 0, {}));
                request->second.start = squad.position;
                request->second.end = {target->state.position.x, target->state.position.y};
                land->searches.emplace(id, LandPathService::begin(land->occupancy, land->arena, request->second));
            }
        }
        if (attack && (kind == AbilityKind::saber_throw || kind == AbilityKind::infection)) {
            const auto& aim = session_detail::land_live_unit(live, payload->target)->state.position;
            land->ongoing_effects.emplace_back(session_detail::LandThrow{{unit.state.entity_id, tick, {}},
                payload->target, kind, unit.state.position, aim, false});
        }
        if (attack && kind == AbilityKind::force_lightning) {
            land->lightning.emplace_back(unit.state.entity_id, payload->target);
            if (const auto* target = session_detail::land_live_unit(live, payload->target))
                session_detail::face_target(*land, unit, *target);
            // WLAB-42: a model without the clip has nothing to hold its caster, and no bolt.
            if (attack->cast_frames) land->ongoing_effects.emplace_back(session_detail::LandLightning{
                unit.state.entity_id, tick, tick + attack->cast_frames, {}});
        }
        if (effect->controls_units()) land_control_apply(live, unit, *payload);
        if (attack && kind == AbilityKind::force_telekinesis)
            land->ongoing_effects.emplace_back(session_detail::LandTelekinesis{
                unit.state.entity_id, payload->target, tick, tick + attack->interval});
        if (attack && kind == AbilityKind::force_whirlwind)
            land->ongoing_effects.emplace_back(session_detail::LandWhirlwind{unit.state.entity_id, tick, {}});
        if (attack && kind == AbilityKind::stun)
            land->ongoing_effects.emplace_back(session_detail::LandStunWave{{unit.state.entity_id, tick, {}}});
        if (attack && kind == AbilityKind::area_effect_stun)
            land->ongoing_effects.emplace_back(session_detail::LandStunBlast{{unit.state.entity_id, tick, {}}});
        if (attack && kind == AbilityKind::drain_life)
            land->ongoing_effects.emplace_back(session_detail::LandDrain{{unit.state.entity_id, tick, {}}});
        if (cloak) {
            stealth_switched_on(unit, tick, kind == AbilityKind::stealth
                ? stealth_duration_factor(unit.state.owner, ledgers) : math::Fixed::from_raw(math::Fixed::scale));
            if (kind == AbilityKind::force_cloak) {
                // WLAB-58: the Force cloak counts trunc(Expiration_Seconds x 30) frames with no duration modifier.
                const auto frames = ability.expiration_seconds.raw() > 0
                    ? stealth_frames(ability.expiration_seconds, math::Fixed::from_raw(math::Fixed::scale))
                    : std::uint64_t{ability.expiration_frames};
                unit.abilities->stealth_end = frames != ability.expiration_frames ? tick + frames : 0;
            }
        }
        // WLAB-85: what sounds with the accepted order. The flame thrower waits for its spray.
        switch (kind) {
        case AbilityKind::force_whirlwind: case AbilityKind::force_confuse: case AbilityKind::force_telekinesis:
        case AbilityKind::stun: case AbilityKind::shield_flare: case AbilityKind::sticky_bomb:
        case AbilityKind::radioactive_contaminate: case AbilityKind::capture_vehicle:
            land->cue(LandAbilityCue::Moment::activated, kind, tick, unit, unit, payload->target);
            break;
        case AbilityKind::tactical_bribe:
            land->cue(LandAbilityCue::Moment::succeeded, kind, tick, unit, unit, payload->target);
            break;
        default: break;
        }
        effect->switched(use, true);
        // WLAB-29: starting the shield stops even a carrier that can move again immediately.
        if (kind == AbilityKind::missile_shield) release_squad_target(*land, live, squad_index, false, tick);
        if (kind == AbilityKind::power_to_weapons || kind == AbilityKind::spread_out) refresh_land_mode(unit, live);
        return {};
    };

    bool taken = true;
    for (const auto id : command.units) {
        auto* unit = session_detail::land_live_unit(live, id);
        const auto squads = land->movement.squads();
        const auto squad = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == id; });
        if (unit == nullptr || unit->state.owner != command.key.player_id || squad == squads.end()) {
            diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                "land ability command requires an owned squad"));
            taken = false;
            continue;
        }
        const auto squad_index = static_cast<std::size_t>(squad - squads.begin());
        const auto members = live_members(*land, live, squad_index);
        Outcome result;
        // WLAB-12: SPREAD_OUT acts only on a company container; on any other object it succeeds and does nothing.
        const bool container = std::any_of(land->content.companies.begin(), land->content.companies.end(),
            [&](const auto& row) { return row.type == unit->state.type_id; });
        // WLAB-70: a team lays one set of mines. Its container applies the handler and every member recharges.
        const auto* const root_profile = kind == AbilityKind::proximity_mines && only_unit == invalid_entity_id
            && (squad->has_formation || squad->generic_team) && unit->abilities ? abilities.find(unit->state.type_id) : nullptr;
        const auto root_slot = root_profile ? ability_slot(*root_profile, kind) : std::nullopt;
        if (root_slot && root_profile->abilities[*root_slot].land_payload) {
            result = switch_unit(*unit, squad_index, &members);
            // The recharge starts when the mines are laid, not while the squad still walks to the point.
            const bool laid = result.ok() && payload->action == AbilityAction::activate
                && !unit->abilities->slots[*root_slot].position;
            if (laid) for (const auto member_id : members) {
                auto* member = session_detail::land_live_unit(live, member_id);
                const auto* held = member && member->abilities ? abilities.find(member->state.type_id) : nullptr;
                const auto index = held ? ability_slot(*held, kind) : std::nullopt;
                if (!index) continue;
                auto& slot = member->abilities->slots[*index];
                slot.started_tick = tick;
                slot.ready_tick = tick + land_recharge(live, *member, held->abilities[*index]);
            }
        } else if (kind == AbilityKind::spread_out && !container) {
            continue;
        } else if (flags.team) {
            // WLAB-03: a team ability acts on the container itself, whose gate needs every member to pass.
            result = switch_unit(*unit, squad_index, &members);
        } else {
            // WLAB-03: any other kind is delegated: each member that holds the ability is commanded, and one failing member
            // fails the command. The container's own switch runs only for SPREAD_OUT; for every other kind the container only
            // reports that some member had the ability.
            bool any_held = false;
            bool release_target = false;
            Outcome first_failure;
            const auto try_unit = [&](LiveUnit& target) {
                const auto* target_profile = target.abilities ? abilities.find(target.state.type_id) : nullptr;
                if (target_profile == nullptr || !ability_slot(*target_profile, kind)) return;
                any_held = true;
                const auto outcome = switch_unit(target, squad_index, nullptr, !squad->has_formation && !squad->generic_team);
                // Only a successful switch-on ends the previous attack for a cloak. A new
                // explicit attack is legal even while the slot is still counting down.
                const bool cloak = kind == AbilityKind::stealth || kind == AbilityKind::force_cloak;
                const bool stop = kind == AbilityKind::hunt || kind == AbilityKind::lure;
                if (outcome.ok() && ((payload->action == AbilityAction::activate && (cloak || stop))
                    || (payload->action == AbilityAction::deactivate && stop)))
                    release_target = true;
                if (!outcome.ok() && first_failure.ok()) first_failure = outcome;
            };
            for (const auto member_id : members)
                if (only_unit == invalid_entity_id || member_id == only_unit) try_unit(*session_detail::land_live_unit(live, member_id));
            if (kind == AbilityKind::spread_out) {
                const auto* profile = unit->abilities ? abilities.find(unit->state.type_id) : nullptr;
                const auto index = profile ? ability_slot(*profile, kind) : std::nullopt;
                const auto active = [&] {
                    return index && *index < unit->abilities->slots.size() && unit->abilities->slots[*index].active;
                };
                const bool before = active();
                try_unit(*unit);
                if (before != active() && land->content.spread_out_spacing
                    && !land->movement.rebuild_rows(squad_index, active() ? *land->content.spread_out_spacing
                        : math::Fixed::from_raw(math::Fixed::scale)) && first_failure.ok())
                    first_failure = {Why::admit_refused, AbilityRefusal::none};
            }
            if (release_target) release_squad_target(*land, live, squad_index,
                kind != AbilityKind::lure && payload->action == AbilityAction::activate, tick);
            result = any_held ? first_failure : Outcome{Why::not_held, AbilityRefusal::none};
        }
        if (!result.ok()) {
            taken = false;
            diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                "land ability " + std::string(to_string(kind)) + " refused: " + describe(result)));
        }
    }
    return taken;
}

// The switch accepts a target through its effect; this names the form of target the kind's own admission wants.
AbilityTargetRule TacticalSession::Impl::land_ability_target_rule(const AbilityKind kind) const {
    constexpr AbilityTargetRule none{false, false};
    const auto* effects = land ? land->content.ability_effects.get() : nullptr;
    const auto* effect = effects != nullptr ? effects->find(kind) : nullptr;
    if (effect == nullptr || !ability_kind_flags(kind).targeted) return none;
    if (effect->controls_units()) return {true, false};
    auto rule = effect->target_rule();
    switch (kind) {
    case AbilityKind::sticky_bomb: case AbilityKind::summon: rule.point = false; break;
    case AbilityKind::place_remote_bomb: case AbilityKind::proximity_mines: case AbilityKind::radioactive_contaminate:
        rule.object = false; break;
    default: break;
    }
    return rule;
}

AbilityTargetRule TacticalSession::land_ability_target_rule(const AbilityKind kind) const {
    return impl_->land_ability_target_rule(kind);
}

// WAB-36, WLAB-80: after the tick's own commands, every unit whose squad holds an attack target walks its abilities in
// authored order and offers that target to each one on autofire. The switch above decides (gate, range, handler), and the
// first ability that takes the target ends the unit's pass. An unrecorded command: a replay derives it again.
// Not modelled: the approach of an attack order to an ability's own range, and abilities that only take a point.
void TacticalSession::Impl::land_ability_autofire(std::vector<LiveUnit>& live, const bool objects_off,
    std::vector<Projectile>& spawned) {
    if (land->combat_state.targets.empty()) return;
    const auto tick = completed_tick;
    // Whether the pass may offer the attack target to this ability: it takes an object and does not want a friendly one.
    const auto offers = [&](const AbilityProfile& ability) {
        if (!ability.supports_autofire) return false;
        const auto rule = land_ability_target_rule(ability.kind);
        return rule.object && rule.relation != AbilityTargetRelation::friendly;
    };
    if (std::none_of(abilities.profiles.begin(), abilities.profiles.end(), [&](const auto& profile) {
            return std::any_of(profile.abilities.begin(), profile.abilities.end(), offers);
        })) return;
    struct Holder { EntityId unit{}, root{}; bool container{}; };
    std::vector<Holder> holders;
    const auto squads = land->movement.squads();
    const auto hold = [&](const Holder& holder) {
        const auto held = land->combat_state.targets.find(holder.root);
        if (held != land->combat_state.targets.end() && held->second.first != invalid_entity_id) holders.push_back(holder);
    };
    // WLAB-03: the container holds the team abilities, its members every other one.
    for (const auto& squad : squads) hold({squad.object, squad.object, true});
    for (const auto& member : land->movement.members()) hold({member.object, squads[member.squad].object, false});
    std::stable_sort(holders.begin(), holders.end(), [](const auto& left, const auto& right) { return left.unit < right.unit; });
    std::vector<core::Diagnostic> refused; // an ability that is not usable now is simply asked again on the next tick
    for (const auto& holder : holders) {
        const auto* unit = session_detail::land_live_unit(live, holder.unit);
        const auto* profile = unit != nullptr && unit->abilities ? abilities.find(unit->state.type_id) : nullptr;
        if (profile == nullptr) continue;
        const auto owner = unit->state.owner;
        const bool departed = std::any_of(quits.begin(), quits.end(), [&](const PlayerQuit& quit) { return quit.player == owner; });
        if (departed && !(setup.departure_policy && std::binary_search(basic_ai.begin(), basic_ai.end(), owner))) continue;
        const bool human = abilities.human(owner);
        for (std::size_t index = 0; index < profile->abilities.size() && index < unit->abilities->slots.size(); ++index) {
            const auto& ability = profile->abilities[index];
            const auto& slot = unit->abilities->slots[index];
            // A bribe that waits for its credits is an order of its own; the pass does not replace it (WLAB-69).
            if (ability.kind == AbilityKind::tactical_bribe && slot.target != invalid_entity_id) continue;
            if (!offers(ability) || ability_kind_flags(ability.kind).team != holder.container || slot.active
                || (human && !slot.autofire) || !ability_ready(ability, slot, {}, tick)) continue;
            const auto held = land->combat_state.targets.find(holder.root);
            if (held == land->combat_state.targets.end()) break;
            const auto* target = session_detail::land_live_unit(live, held->second.first);
            if (target == nullptr || (target->durability && target->durability->hull.raw() <= 0)
                || !is_hostile_to(owner, target->state.owner)) break;
            refused.clear();
            if (land_ability_command(live, {synthesised_command_key(tick, owner, holder.unit), {holder.root},
                    AbilityPayload{ability.kind, AbilityAction::activate, held->second.first}}, refused, objects_off, spawned,
                    holder.unit)) break;
        }
    }
}

std::vector<std::pair<EntityId, EntityId>> TacticalSession::Impl::land_waiting_bribes(std::vector<LiveUnit>& live) const {
    std::vector<std::pair<EntityId, EntityId>> result;
    if (land->content.bribes.empty()) return result;
    for (auto& unit : live)
        if (const auto* slot = session_detail::land_bribe_order(abilities, unit))
            result.emplace_back(unit.state.entity_id, slot->target);
    return result;
}

// WLAB-69: a bribe that could not be paid stays the unit's order. It is asked again on every tick, as an unrecorded command
// that a replay derives again: it goes through once the credits are there, and requests the fail sound until then.
void TacticalSession::Impl::land_bribe_retry(std::vector<LiveUnit>& live,
    const std::span<const std::pair<EntityId, EntityId>> waiting, const bool objects_off, std::vector<Projectile>& spawned) {
    std::vector<core::Diagnostic> refused;
    for (const auto& [id, wanted] : waiting) {
        auto* unit = session_detail::land_live_unit(live, id);
        auto* slot = unit ? session_detail::land_bribe_order(abilities, *unit) : nullptr;
        if (!slot || slot->target != wanted) continue; // this tick's commands or an earlier bribe took its place
        const auto* target = session_detail::land_live_unit(live, wanted);
        if (!target || (target->durability && target->durability->hull.raw() <= 0)
            || !is_hostile_to(unit->state.owner, target->state.owner)) {
            slot->target = invalid_entity_id;
            continue;
        }
        const auto members = land->movement.members();
        const auto member = std::ranges::lower_bound(members, id, {}, &LandMovingMember::object);
        if (member == members.end() || member->object != id) continue;
        const auto root = land->movement.squads()[member->squad].object;
        // Any other refusal (out of range, a held caster) keeps the order and is silent.
        refused.clear();
        static_cast<void>(land_ability_command(live, {synthesised_command_key(completed_tick, unit->state.owner, id), {root},
            AbilityPayload{AbilityKind::tactical_bribe, AbilityAction::activate, wanted}}, refused, objects_off, spawned, id));
    }
}

std::uint32_t TacticalSession::Impl::thrown_remote_bombs(const PlayerId owner) const noexcept {
    return static_cast<std::uint32_t>(std::count_if(ability_spawns.begin(), ability_spawns.end(), [&](const auto& spawn) {
        return spawn.kind == AbilityKind::place_remote_bomb && spawn.owner == owner && !spawn.detonated;
    }));
}

void TacticalSession::Impl::throw_land_bomb(const LiveUnit& source, const AbilityKind kind, const AbilityProfile& ability,
    const EntityId target, const math::Vec3& aim, std::vector<Projectile>& launched) {
    if (!ability.spawned || !ability.spawned->flight || !ability.land_payload) return;
    const auto& spawn = *ability.spawned;
    const auto pose = math::to_matrix(source.state.rotation, source.state.position);
    const auto hand = pose ? math::transform_point(pose.value(), spawn.hand) : core::Result<math::Vec3>::failure(pose.error());
    if (!hand || !detail::grenade_lob(*spawn.flight, spawn.speed, hand.value(), aim)) return;
    CombatEvent shot;
    shot.tick = completed_tick;
    shot.shooter = source.state.entity_id;
    shot.weapon = object_weapon;
    shot.target = target;
    shot.origin = hand.value();
    shot.aim = aim;
    ShotProfile profile;
    profile.damage = spawn.damage;
    profile.damage_type = spawn.damage_type;
    profile.speed = spawn.speed;
    profile.acceleration = spawn.acceleration; // WPJ-08
    profile.max_travel = spawn.max_travel;
    profile.shield_damage = spawn.shield_damage;
    profile.hitpoint_damage = spawn.hitpoint_damage;
    profile.blast = spawn.blast;
    profile.flight = spawn.flight;
    auto bomb = detail::launch_projectile(shot, profile, source.state.owner, true, next_projectile, {});
    if (!bomb) return;
    ++next_projectile;
    bomb.value().source_damage_factor = math::Fixed::from_raw(math::Fixed::scale + source.upgrade_bonuses[1].raw());
    // WLAB-39: a remote bomb has no fuse until DETONATE_REMOTE_BOMB gives it one.
    ability_spawns.push_back({bomb.value().id, spawn.type, kind, source.state.owner, source.state.entity_id, hand.value(),
        source.state.rotation, kind == AbilityKind::place_remote_bomb ? 0
            : completed_tick + std::max<std::uint32_t>(1, ability.land_payload->fuse), false, {}});
    launched.push_back(std::move(bomb).value());
}

// Service in activation order. Damage joins the ordinary land impact and death journal.
void TacticalSession::Impl::land_charge_service(const std::vector<LiveUnit>& live, std::vector<session_detail::LandObjectCommand>& hits,
    std::vector<Projectile>& launched) {
    const auto tick = completed_tick;
    const auto locate = [&](EntityId id) -> std::optional<math::Vec3> {
        const auto* body = session_detail::land_live_unit(live, id);
        return body ? std::optional{body->state.position} : std::nullopt;
    };
    const auto eligible = [&](PlayerId owner, const LiveUnit& body) {
        return body.durability && body.durability->hull.raw() > 0 && !land->requests.contains(body.state.entity_id)
            && is_hostile_to(owner, body.state.owner);
    };
    const auto any = [&](PlayerId owner, math::Vec3, math::Fixed, auto within) {
        return std::any_of(live.begin(), live.end(), [&](const auto& body) {
            return eligible(owner, body) && within(body.state.position);
        });
    };
    // UNVERIFIED: a special attack uses the squad's last admitted combat target. The spawned body
    // arrives at the sampled point and carries the proximity trigger until destroyed.
    if (!land->content.spawn_attacks.empty()) {
        auto& effects = land->ongoing_effects;
        std::erase_if(effects, [&](const auto& item) {
            const auto* clock = std::get_if<session_detail::LandSpawnClock>(&item);
            return clock && clock->ready <= tick;
        });
        for (const auto& member : land->movement.members()) {
            const auto* body = session_detail::land_live_unit(live, member.object);
            if (!body) continue;
            const auto found = land->content.spawn_attacks.find(body->state.type_id);
            if (found == land->content.spawn_attacks.end()) continue;
            const auto squad = land->movement.squads()[member.squad].object;
            const auto held = land->combat_state.targets.find(squad);
            if (held == land->combat_state.targets.end() || !held->second.first) continue;
            const auto* target = session_detail::land_live_unit(live, held->second.first);
            if (!target || !eligible(body->state.owner, *target)) continue;
            const auto& data = found->second;
            math::Fixed dx, dy, distance;
            if (!math::try_subtract(target->state.position.x, body->state.position.x, dx)
                || !math::try_subtract(target->state.position.y, body->state.position.y, dy)
                || !math::try_length(math::Vec2{dx, dy}, distance)
                || distance < data.min_range || distance > data.max_range) continue;
            if (std::any_of(effects.begin(), effects.end(), [&](const auto& item) {
                const auto* clock = std::get_if<session_detail::LandSpawnClock>(&item);
                const auto* spawn = std::get_if<session_detail::LandCharge>(&item);
                return (clock && clock->caster == member.object)
                    || (spawn && spawn->kind == AbilityKind::none && spawn->caster == member.object);
            })) continue;
            effects.emplace_back(session_detail::LandSpawnClock{member.object, tick + data.interval});
            effects.emplace_back(session_detail::LandCharge{body->state.owner, body->state.type_id, {},
                target->state.position, session_detail::ChargeTrigger::timer, tick, tick, tick + data.delay,
                {}, AbilityKind::none, member.object});
        }
    }
    const auto destroy = [&](const session_detail::LandCharge& charge) {
        hits.emplace_back(session_detail::LandPayloadDeath{charge.host, charge.owner});
    };
    const auto service = [&](auto& item) {
        if (const auto* summon = std::get_if<session_detail::LandSummon>(&item))
            return !locate(summon->squad) && !land->garrison_entries.contains(summon->squad);
        auto* charge = std::get_if<session_detail::LandCharge>(&item);
        if (!charge || charge->kind == AbilityKind::deploy_troopers) return false;
        // WLAB-62: consume once on activation. Only the sampled position survives the creation delay.
        if (charge->kind == AbilityKind::summon) {
            if (charge->host) destroy(*charge);
            charge->host = invalid_entity_id;
            return false;
        }
        const bool spawned = charge->kind == AbilityKind::none;
        if (spawned && !charge->host) return false;
        if (charge->host && !locate(charge->host)) return true;
        if (charge->kind == AbilityKind::proximity_mines) {
            // WHZ-61, WLAB-70: on every fifth frame an armed mine looks for a moving enemy whose centre lies within the radius
            // in 3D. It then dies, and its death makes the blast, as when it is shot.
            constexpr std::uint64_t look_frames = 5;
            const auto mine = locate(charge->host);
            if (!mine || tick < charge->armed || tick % look_frames != 0) return false;
            if (std::none_of(live.begin(), live.end(), [&](const auto& body) {
                    math::Vec3 offset{};
                    return eligible(charge->owner, body) && !land->static_roots.contains(body.state.entity_id)
                        && math::try_subtract(body.state.position.x, mine->x, offset.x)
                        && math::try_subtract(body.state.position.y, mine->y, offset.y)
                        && math::try_subtract(body.state.position.z, mine->z, offset.z)
                        && math::compare_squared_lengths(offset, {charge->radius, {}, {}}) <= 0;
                })) return false;
            destroy(*charge);
            return true;
        }
        if (charge->winding()) {
            const auto* source = session_detail::land_live_unit(live, charge->caster);
            if (!source) return true;
            if (tick < charge->armed) return false;
            const auto* thrower = abilities.find(charge->type);
            const auto held = thrower ? ability_slot(*thrower, charge->kind) : std::nullopt;
            auto aim = charge->point;
            if (const auto* target = session_detail::land_live_unit(live, charge->host)) {
                const auto* body = combat.find(target->state.type_id);
                aim = target->state.position;
                if (body && !math::try_add(aim.z, body->ranged_target_z_adjust, aim.z)) return true;
            }
            if (held) throw_land_bomb(*source, charge->kind, thrower->abilities[*held], charge->host, aim, launched);
            return true;
        }
        const bool spray = charge->kind == AbilityKind::radioactive_contaminate;
        const auto center = spray && tick >= charge->armed ? charge->position(locate)
            : charge->detonation(tick, std::nullopt, locate, any);
        if (!center) return false;
        const auto* profile = abilities.find(charge->type);
        const auto slot = profile ? ability_slot(*profile, charge->kind) : std::nullopt;
        if (!spawned && (!slot || !profile->abilities[*slot].land_payload)) return true;
        if (spawned && !land->content.spawn_attacks.contains(charge->type)) return true;
        const auto& data = spawned ? land->content.spawn_attacks.at(charge->type) : *profile->abilities[*slot].land_payload;
        if (charge->kind == AbilityKind::self_destruct && !data.object) {
            destroy(*charge);
            return true;
        }
        // The first pulse is the moment the contamination appears; every pulse moves `armed` on.
        if (spray && charge->armed == charge->placed + data.delay)
            land->cues.push_back({tick, LandAbilityCue::Moment::contaminated, charge->kind, charge->type, charge->caster, {}, {},
                data.object, charge->owner, *center, 0});
        // UNVERIFIED: full strength within the planar radius, hostile bodies only.
        auto area = *charge;
        area.trigger = session_detail::ChargeTrigger::proximity;
        area.radius = data.radius;
        PlayerCommand hit{};
        hit.key.player_id = charge->owner;
        hit.payload = DamagePayload{data.damage};
        for (const auto& body : live) {
            if (!eligible(charge->owner, body) || !area.in_range(*center, body.state.position)) continue;
            if (spray && data.categories) {
                const auto* victim = combat.find(body.state.type_id);
                if (!victim || !(victim->category_bits & data.categories)) continue;
            }
            hit.units.push_back(body.state.entity_id);
        }
        if (!hit.units.empty()) hits.push_back(std::move(hit));
        if (spawned || charge->kind == AbilityKind::self_destruct) destroy(*charge);
        if (spawned) {
            // WLAB-63: both recharge and one second since detonation must have elapsed.
            item = session_detail::LandSpawnClock{charge->caster, tick + logical_frames_per_second};
            return false;
        }
        // WLAB-64/73: pulse only during the contamination object's lifetime.
        if (spray && data.interval && tick + data.interval < charge->deadline) {
            charge->armed = tick + data.interval;
            return false;
        }
        return true;
    };
    // Update retained timers in activation order. A removal predicate must not modify its argument.
    auto& effects = land->ongoing_effects;
    auto out = effects.begin();
    for (auto it = effects.begin(); it != effects.end(); ++it) {
        if (service(*it)) continue;
        if (out != it) *out = std::move(*it);
        ++out;
    }
    effects.erase(out, effects.end());
}

// WLAB-57/68: the held nested slot outlives the instant command. Its context names
// the physical actor and target. The service frame first gates the animation and,
// for Force Sight, then the end of the reveal.
std::vector<PlayerId> TacticalSession::Impl::land_channel_service(std::vector<LiveUnit>& live) {
    std::vector<PlayerId> reveals;
    for (auto& holder : live) {
        if (!holder.abilities) continue;
        const auto* profile = abilities.find(holder.state.type_id);
        if (!profile) continue;
        for (std::size_t i = 0; i < profile->special.size(); ++i) {
            const auto& handler = profile->special[i];
            auto& channel = holder.abilities->special.slots[i];
            if (!handler.land_channel || !channel.context) continue;
            const auto* actor = session_detail::land_live_unit(live, channel.context->owner);
            const bool sight = handler.kind == SpecialAbilityKind::force_sight;
            const auto clear = [&] {
                channel.context.reset();
                channel.next_service_frame = 0;
                channel.enabled = false;
            };
            const bool unavailable = !actor || actor->state.owner != holder.state.owner
                || (actor->durability && actor->durability->hull.raw() <= 0)
                || land->garrison_hiding(channel.context->owner);
            const bool moving = !unavailable && actor->state.order.kind != OrderKind::stop
                && actor->state.order.kind != OrderKind::none;
            if (unavailable || moving || (sight && land_force_disabled(channel.context->owner, completed_tick))) {
                if (sight && !channel.enabled)
                    if (const auto slot = ability_slot(*profile, AbilityKind::force_sight))
                        holder.abilities->slots[*slot].ready_tick = completed_tick;
                clear();
                continue;
            }
            if (sight) {
                if (completed_tick >= channel.next_service_frame) {
                    if (channel.enabled) {
                        clear();
                        continue;
                    }
                    channel.enabled = true;
                    channel.next_service_frame = completed_tick + handler.land_channel->active_frames;
                }
                if (channel.enabled) reveals.push_back(holder.state.owner);
            } else if (completed_tick >= channel.next_service_frame) {
                auto* target = session_detail::land_live_unit(live, channel.context->target);
                if (target && target->durability && target->durability->hull.raw() > 0
                    && !land->garrison_hiding(target->state.entity_id) && allied(actor->state.owner, target->state.owner))
                    if (const auto* health = health_profile(*target)) target->durability->hull = health->max_hull;
                clear();
            }
        }
    }
    std::sort(reveals.begin(), reveals.end());
    reveals.erase(std::unique(reveals.begin(), reveals.end()), reveals.end());
    return reveals;
}

// WLAB-55: the planar distance to a victim within a directed drain's radius plus the victim's hard radius (FM-04: the diagonal of
// its hard half extents), or nothing beyond it.
std::optional<math::Fixed> TacticalSession::Impl::land_drain_distance(const LandAttackProfile& drain, const math::Vec3& from,
    const LiveUnit& victim) const {
    math::Fixed dx, dy, distance, hard, reach;
    const auto* shape = combat.footprint(victim.state.type_id);
    if ((shape && !math::try_length(math::Vec2{shape->x_extent, shape->y_extent}, hard))
        || !math::try_add(drain.radius, hard, reach)
        || !math::try_subtract(victim.state.position.x, from.x, dx)
        || !math::try_subtract(victim.state.position.y, from.y, dy)
        || !math::try_length(math::Vec2{dx, dy}, distance) || distance > reach) return std::nullopt;
    return distance;
}

// WLAB-55: a directed drain is offered on every frame its caster has a target within the drain radius, and not only when the
// order is given. The attack range limits only what the scan finds. The caster stops for it. One that ran before must have rested.
core::Result<void> TacticalSession::Impl::land_drain_start(const std::vector<LiveUnit>& live, const PartitionExecutor& executor) {
    using math::Fixed;
    using Result = core::Result<void>;
    const auto tick = completed_tick;
    std::vector<std::pair<TypeId, const LandAttackProfile*>> drains; // ascending type, as the map
    for (const auto& [type, rows] : land->content.attacks) {
        static_cast<void>(rows);
        if (const auto* drain = land->content.attack(type, AbilityKind::drain_life, true)) drains.emplace_back(type, drain);
    }
    if (drains.empty()) return Result::success();
    std::set<EntityId> busy;
    for (const auto& effect : land->ongoing_effects)
        if (const auto* drain = std::get_if<session_detail::LandDrain>(&effect); drain && (drain->ready == 0 || drain->ready > tick))
            busy.insert(drain->victims.caster);
    const auto members = land->movement.members();
    const auto squads = land->movement.squads();
    struct Start { EntityId caster{}, victim{}; std::optional<std::size_t> squad; };
    std::array<std::vector<Start>, tick_partition_count> starts;
    const auto gathered = executor.execute_phase("land-drain-start", tick_partition_count, [&](const std::size_t part) {
        const auto range = partition_range(part, live.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto& unit = live[i];
            const auto id = unit.state.entity_id;
            const auto row = std::lower_bound(drains.begin(), drains.end(), unit.state.type_id,
                [](const auto& entry, const TypeId key) { return entry.first < key; });
            if (row == drains.end() || row->first != unit.state.type_id || busy.contains(id) || land->held_by_attack(id)) continue;
            const auto& data = *row->second;
            const auto body = std::lower_bound(members.begin(), members.end(), id,
                [](const auto& entry, const EntityId key) { return entry.object < key; });
            const bool mobile = body != members.end() && body->object == id;
            auto aimed = unit.combat ? unit.combat->attack_target : invalid_entity_id;
            if (mobile) {
                if (land->duel(id)) continue;
                const auto& squad = squads[body->squad];
                // WLAB-55: on a plain move only a unit with a turret looks for targets. The order's kind outlives the walk,
                // so it is the walk that counts: a caster that has arrived drains what it finds there.
                if (unit.state.order.kind == OrderKind::move && session_detail::land_squad_under_way(*land, squad)) {
                    const auto* guns = combat.find(unit.state.type_id);
                    if (!guns || std::none_of(guns->weapons.begin(), guns->weapons.end(),
                            [](const auto& weapon) { return weapon.object_turret.has_value(); })) continue;
                }
                const auto held = land->combat_state.targets.find(squad.object);
                aimed = held == land->combat_state.targets.end() ? invalid_entity_id : held->second.first;
            }
            if (aimed == invalid_entity_id) continue;
            // A target squad stands for its nearest member the drain can take.
            const LiveUnit* victim = nullptr;
            Fixed nearest;
            const auto consider = [&](const EntityId candidate) {
                const auto* other = session_detail::land_live_unit(live, candidate);
                const auto* profile = other ? combat.find(other->state.type_id) : nullptr;
                if (!other || !other->durability || !profile
                    || !is_hostile_to(unit.state.owner, other->state.owner)
                    || !special_type_matches(data.filter, other->state.type_id, profile->category_bits)) return;
                const auto distance = land_drain_distance(data, unit.state.position, *other);
                if (!distance || (victim && *distance >= nearest)) return;
                victim = other;
                nearest = *distance;
            };
            consider(aimed);
            if (!victim) for (const auto& other : members) if (squads[other.squad].object == aimed) consider(other.object);
            if (!victim) continue;
            starts[part].push_back({id, victim->state.entity_id, mobile ? std::optional{std::size_t{body->squad}} : std::nullopt});
        }
    });
    if (!gathered) return gathered;
    for (const auto& part : starts) for (const auto& start : part) {
        if (start.squad && land->movement.member_count(*start.squad) == 1) {
            const auto id = land->movement.squads()[*start.squad].object;
            session_detail::release_land_formation_member(*land, id);
            land->searches.erase(id);
            static_cast<void>(land->movement.drop_order(*start.squad));
        }
        session_detail::LandDrain drain;
        drain.victims = {start.caster, tick, {start.victim}};
        drain.charged = true;
        land->ongoing_effects.emplace_back(std::move(drain));
    }
    return Result::success();
}

std::vector<LandBeamView> TacticalSession::Impl::land_beam_views() const {
    std::vector<LandBeamView> result;
    if (!land) return result;
    const auto type_of = [&](const EntityId id) {
        const auto found = handles.find(id);
        return found == handles.end() ? TypeId{} : registry.get<Identity>(found->second).type_id;
    };
    for (const auto& effect : land->ongoing_effects) {
        if (const auto* drain = std::get_if<session_detail::LandDrain>(&effect)) {
            for (const auto victim : drain->victims.damaged)
                result.push_back({drain->victims.caster, victim, drain->victims.started, drain->charged,
                    AbilityKind::drain_life, type_of(drain->victims.caster), drain->victims.started, 0});
        } else if (const auto* bolt = std::get_if<session_detail::LandLightning>(&effect)) {
            const auto type = type_of(bolt->caster);
            const auto* data = land->content.attack(type, AbilityKind::force_lightning);
            for (const auto victim : bolt->victims)
                result.push_back({bolt->caster, victim, bolt->started + (data ? data->bolt_frames : 0U), false,
                    AbilityKind::force_lightning, type, bolt->started, bolt->finish});
        } else if (const auto* hack = std::get_if<session_detail::LandHack>(&effect)) {
            const auto type = type_of(hack->root);
            const auto rule = land->content.hacks.find(type);
            if (rule == land->content.hacks.end() || hack->finish < rule->second.frames) continue;
            const auto began = hack->finish - rule->second.frames;
            result.push_back({hack->member, hack->target, began, false, AbilityKind::targeted_hack, type, began, hack->finish});
        }
    }
    if (!land_repairs()) return result;
    for (const auto& [id, handle] : handles) {
        static_cast<void>(id);
        const auto* able = registry.try_get<Abilities>(handle);
        if (!able) continue;
        if (const auto repair = land_repair_view(registry.get<Identity>(handle).type_id, able->value)) result.push_back(*repair);
    }
    return result;
}

bool TacticalSession::Impl::land_repairs() const {
    return std::any_of(abilities.profiles.begin(), abilities.profiles.end(), [](const auto& profile) {
        return std::any_of(profile.special.begin(), profile.special.end(),
            [](const auto& special) { return special.kind == SpecialAbilityKind::repair; });
    });
}

void TacticalSession::Impl::publish_land_cues(const SensorField& field, const std::span<const TacticalInstance> instances) {
    if (!land || land->cues.empty()) return;
    std::vector<LandAbilityCue> list;
    if (land_cues) std::ranges::copy_if(*land_cues, std::back_inserter(list),
        [&](const auto& cue) { return cue.tick + land_cue_services >= completed_tick; });
    for (auto& cue : land->cues) {
        const auto shown = std::ranges::lower_bound(instances, cue.object, {}, &TacticalInstance::entity_id);
        cue.visible_to = cue.object != invalid_entity_id && shown != instances.end() && shown->entity_id == cue.object
            ? shown->visible_to
            : visible_to(field, fog ? &*fog : nullptr, cue.owner, cue.position, cue.type, math::identity_quat());
        list.push_back(cue);
    }
    land->cues.clear();
    land_cues = std::make_shared<const std::vector<LandAbilityCue>>(std::move(list));
}

std::vector<LandAbilityRun> TacticalSession::Impl::land_ability_runs() const {
    std::vector<LandAbilityRun> result;
    if (!land) return result;
    for (const auto& effect : land->ongoing_effects) {
        if (const auto* shot = std::get_if<LandThrow>(&effect); shot && shot->kind == AbilityKind::saber_throw) {
            const auto& flight = shot->flight;
            const auto found = handles.find(flight.caster);
            if (found == handles.end()) continue;
            const auto& caster = registry.get<Identity>(found->second);
            const auto* attack = land->content.attack(caster.type_id, shot->kind);
            if (!attack) continue;
            const auto& origin = registry.get<Placement>(found->second).position;
            // On return the destination becomes the caster. The blade is still on the captured line.
            const auto& aim = shot->returning ? shot->position : shot->destination;
            math::Vec3 bearing;
            if (!math::try_subtract(aim.x, origin.x, bearing.x) || !math::try_subtract(aim.y, origin.y, bearing.y)
                || !math::try_subtract(aim.z, origin.z, bearing.z)) continue;
            result.push_back({flight.caster, shot->kind, caster.type_id, flight.started,
                LandSaberView{caster.owner, bearing, shot->position, completed_tick > flight.started + attack->damage_frame,
                    shot->returning}});
            continue;
        }
        const auto* charge = std::get_if<session_detail::LandCharge>(&effect);
        if (!charge || charge->kind != AbilityKind::radioactive_contaminate) continue;
        const auto* profile = abilities.find(charge->type);
        const auto slot = profile ? ability_slot(*profile, charge->kind) : std::nullopt;
        if (!slot || !profile->abilities[*slot].land_payload) continue;
        const auto started = charge->placed + profile->abilities[*slot].land_payload->delay;
        if (completed_tick > started) result.push_back({charge->caster, charge->kind, charge->type, started});
    }
    const auto sights = [](const auto& special) { return special.kind == SpecialAbilityKind::force_sight && special.land_channel; };
    if (std::none_of(abilities.profiles.begin(), abilities.profiles.end(), [&](const auto& profile) {
            return std::any_of(profile.special.begin(), profile.special.end(), sights);
        })) return result;
    for (const auto& [id, handle] : handles) {
        static_cast<void>(id);
        const auto* able = registry.try_get<Abilities>(handle);
        const auto type = registry.get<Identity>(handle).type_id;
        const auto* profile = able ? abilities.find(type) : nullptr;
        if (profile) for (std::size_t i = 0; i < profile->special.size() && i < able->value.special.slots.size(); ++i) {
            const auto& slot = able->value.special.slots[i];
            if (sights(profile->special[i]) && slot.context && slot.enabled)
                result.push_back({slot.context->owner, AbilityKind::force_sight, type,
                    slot.next_service_frame - profile->special[i].land_channel->active_frames});
        }
    }
    return result;
}

std::optional<LandBeamView> TacticalSession::Impl::land_repair_view(const TypeId type, const AbilityState& state) const {
    const auto* profile = abilities.find(type);
    if (profile) for (std::size_t i = 0; i < profile->special.size() && i < state.special.slots.size(); ++i) {
        const auto& handler = profile->special[i];
        const auto& slot = state.special.slots[i];
        if (handler.kind != SpecialAbilityKind::repair || !handler.land_channel || !slot.context
            || slot.next_service_frame < handler.land_channel->windup_frames) continue;
        const auto began = slot.next_service_frame - handler.land_channel->windup_frames;
        return LandBeamView{slot.context->owner, slot.context->target, began, false, AbilityKind::targeted_repair,
            type, began, slot.next_service_frame};
    }
    return std::nullopt;
}

// Service in activation order. The hit list is consumed by land combat before the tick
// commits, so a kill takes the same roster, garrison and occupancy path as other damage.
core::Result<void> TacticalSession::Impl::land_attack_service(std::vector<LiveUnit>& live,
    const PartitionExecutor& executor, std::span<const std::optional<math::Fixed>> aim_headings, const bool cease_fire) {
    using math::Fixed;
    const auto tick = completed_tick;
    auto& hits = land->attack_hits;
    // The land prefix may already have scheduled an exchange hit.
    land->stun_reveals.clear();
    auto result = core::Result<void>::success();
    // WLU-03..06: a listed physical target redirects its squad. Gather without
    // modifying the roster, then change orders in lurer and squad order.
    for (const auto& source : live) {
        if (!source.abilities) continue;
        const auto* profile = abilities.find(source.state.type_id);
        const auto index = profile ? ability_slot(*profile, AbilityKind::lure) : std::nullopt;
        if (!index || !profile->abilities[*index].lure) continue;
        const auto& slot = source.abilities->slots[*index];
        const auto& lure = *profile->abilities[*index].lure;
        if (!slot.active || !lure_pulses(lure, slot.started_tick, tick)) continue;
        const auto members = land->movement.members();
        const auto squads = land->movement.squads();
        std::array<std::vector<std::size_t>, tick_partition_count> selected;
        result = executor.execute_phase("land-lure", tick_partition_count, [&](std::size_t part) {
            const auto range = partition_range(part, members.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto* body = session_detail::land_live_unit(live, members[i].object);
                if (!body || !std::binary_search(lure.target_types.begin(), lure.target_types.end(), body->state.type_id)
                    || !is_hostile_to(source.state.owner, body->state.owner)) continue;
                Fixed dx, dy, dz;
                if (math::try_subtract(body->state.position.x, source.state.position.x, dx)
                    && math::try_subtract(body->state.position.y, source.state.position.y, dy)
                    && math::try_subtract(body->state.position.z, source.state.position.z, dz)
                    && math::compare_squared_lengths(math::Vec3{dx, dy, dz}, math::Vec3{lure.radius, {}, {}}) <= 0)
                    selected[part].push_back(members[i].squad);
            }
        });
        if (!result) return result;
        std::set<std::size_t> redirected;
        for (const auto& part : selected) redirected.insert(part.begin(), part.end());
        for (const auto squad : redirected) {
            const auto id = squads[squad].object;
            auto* root = session_detail::land_live_unit(live, id);
            if (!root || land->movement.builder_locked(squad) || session_detail::land_squad_jumping(*land, squad)
                || (root->state.order.kind == OrderKind::attack && root->state.order.target == source.state.entity_id)) continue;
            land->cancel_boarding(id);
            session_detail::land_forget_waiting(abilities, *root);
            for (const auto& member : land->movement.members())
                if (auto* child = member.squad == squad ? session_detail::land_live_unit(live, member.object) : nullptr)
                    session_detail::land_forget_waiting(abilities, *child);
            release_squad_target(*land, live, squad, false, tick);
            // WLU-05/07: the pulse follows this tick's attack walk. Issue for its
            // next pass so ordinary range, fog, flight and replanning rules apply.
            root->state.order.kind = OrderKind::attack;
            root->state.order.issued_tick = tick + 1;
            root->state.order.target = source.state.entity_id;
            for (const auto& body : members) if (body.squad == squad) {
                auto* child = session_detail::land_live_unit(live, body.object);
                if (!child) continue;
                child->state.order = root->state.order;
                if (!child->combat) continue;
                child->combat->attack_target = source.state.entity_id;
                child->combat->direct = true;
                child->combat->next_scan_frame = tick;
            }
        }
    }
    // WLAB-42/43: take current health, always including the commanded victim first.
    // Secondary victims share one centre even when a closer chain would reach farther.
    for (const auto& [caster, primary] : land->lightning) {
        const auto* source = session_detail::land_live_unit(live, caster);
        const auto* target = session_detail::land_live_unit(live, primary);
        if (!source || !target || !target->durability) continue;
        const auto* data = land->content.attack(source->state.type_id, AbilityKind::force_lightning);
        if (!data) continue;
        session_detail::LandLightning* cast = nullptr; // the running cast keeps its victims for the bolts
        for (auto& effect : land->ongoing_effects)
            if (auto* running = std::get_if<session_detail::LandLightning>(&effect); running && running->caster == caster) cast = running;
        if (cast) cast->victims = {primary};
        // WLAB-42: the bolts hold on to the bodies. When the last one leaves the map the cast ends and frees its caster at the
        // next service, although the clip still runs. A type without a row leaves a body that outlasts the clip.
        std::uint32_t last_body = 0;
        bool bodies_leave = true;
        const auto struck = [&](const TypeId type) {
            const auto body = land->content.lightning_bodies.find(type);
            if (body == land->content.lightning_bodies.end()) bodies_leave = false;
            else last_body = std::max(last_body, body->second);
        };
        const auto end_with_bodies = [&] {
            if (cast && bodies_leave)
                cast->finish = std::min(cast->finish, cast->started + std::max<std::uint64_t>(last_body, 1));
        };
        struck(target->state.type_id);
        hits.push_back({primary, source->state.owner, target->durability->hull, {}, false, DamageKind::force_lightning});
        if (data->max_victims <= 1 || data->radius <= Fixed{}) { end_with_bodies(); continue; }
        std::array<std::vector<std::size_t>, tick_partition_count> candidates;
        auto found = executor.execute_phase("land-lightning", tick_partition_count, [&](std::size_t part) {
            const auto range = partition_range(part, live.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto& unit = live[i];
                if (!unit.durability || unit.state.entity_id == primary
                    || !is_hostile_to(source->state.owner, unit.state.owner)) continue;
                const auto* profile = combat.find(unit.state.type_id);
                if (!profile || !profile->living_projectile_collision
                    || !special_type_matches(data->filter, unit.state.type_id, profile->category_bits)) continue;
                Fixed dx, dy, distance;
                if (math::try_subtract(unit.state.position.x, target->state.position.x, dx)
                    && math::try_subtract(unit.state.position.y, target->state.position.y, dy)
                    && math::try_length(math::Vec2{dx, dy}, distance) && distance <= data->radius)
                    candidates[part].push_back(i);
            }
        });
        if (!found) return found;
        std::uint32_t count = 1;
        for (const auto& player : setup.players) for (const auto& part : candidates) for (const auto i : part) {
            if (count >= data->max_victims) break;
            const auto& victim = live[i];
            if (victim.state.owner != player.player_id) continue;
            hits.push_back({victim.state.entity_id, source->state.owner, victim.durability->hull, {}, false,
                DamageKind::force_lightning});
            if (cast) cast->victims.push_back(victim.state.entity_id);
            struck(victim.state.type_id);
            ++count;
        }
        end_with_bodies();
    }
    land->lightning.clear();
    // LR11-26/27: collect the first observation per recipient in carrier order. A direct
    // hit always wins, even if the existing infection expires in this frame.
    std::map<EntityId, TypeId> direct, exposed;
    std::set<EntityId> infected_ids;
    std::map<EntityId, session_detail::LandInfected> pending_exposure;
    for (const auto& effect : land->ongoing_effects) {
        const auto* infection = std::get_if<session_detail::LandInfected>(&effect);
        if (!infection) continue;
        if (infection->remaining) infected_ids.insert(infection->victim);
        else pending_exposure.emplace(infection->victim, *infection);
    }
    std::map<EntityId, std::uint64_t> stuns;
    if (!cease_fire) if (auto started = land_drain_start(live, executor); !started) return started;
    const auto service_attack = [&](session_detail::LandOngoingEffect& effect) {
        if (!result) return false;
        if (auto* shot = std::get_if<session_detail::LandThrow>(&effect)) {
            const auto* source = session_detail::land_live_unit(live, shot->flight.caster);
            // UNVERIFIED: cancel a flight on caster loss and use one contact per victim
            // within the authored projectile stun radius on the outbound and return path.
            if (!source) return true;
            const auto* data = land->content.attack(source->state.type_id, shot->kind);
            if (!data || data->speed <= Fixed{}) return true;
            const auto elapsed = tick - shot->flight.started;
            if (elapsed < data->damage_frame) return false;
            // WLAB-66: a close impact can precede the end of the toss. Keep its
            // existing hit record through release so it cannot deliver twice.
            if (shot->kind == AbilityKind::infection && !shot->flight.damaged.empty())
                return elapsed >= data->toss_release_frame;
            const auto contact = [&](EntityId id) {
                const auto amount = scale_hit_amount(data->amount,
                    Fixed::from_raw(Fixed::scale + source->upgrade_bonuses[1].raw()));
                Hit hit{amount, data->damage_type, true, data->shield_damage, data->hitpoint_damage, hull_target};
                hit.source = source->state.entity_id;
                hits.push_back({id, source->state.owner, amount, hit});
            };
            if (shot->returning) shot->destination = source->state.position;
            Fixed dx, dy, dz;
            if (!math::try_subtract(shot->destination.x, shot->position.x, dx)
                || !math::try_subtract(shot->destination.y, shot->position.y, dy)
                || !math::try_subtract(shot->destination.z, shot->position.z, dz)) return true;
            const auto distance = math::length(math::Vec3{dx, dy, dz});
            if (!distance) return true;
            if (shot->returning && distance.value() < data->catch_distance) return true;
            const bool arrived = distance.value() <= data->speed;
            if (arrived) shot->position = shot->destination;
            else {
                Fixed scale, sx, sy, sz;
                if (!math::try_divide(data->speed, distance.value(), scale)
                    || !math::try_multiply(dx, scale, sx) || !math::try_multiply(dy, scale, sy)
                    || !math::try_multiply(dz, scale, sz) || (sx == Fixed{} && sy == Fixed{} && sz == Fixed{})
                    || !math::try_add(shot->position.x, sx, shot->position.x)
                    || !math::try_add(shot->position.y, sy, shot->position.y)
                    || !math::try_add(shot->position.z, sz, shot->position.z)) return true;
            }
            if (shot->kind == AbilityKind::infection) {
                if (!arrived) return false;
                const auto* victim = session_detail::land_live_unit(live, shot->target);
                if (victim && victim->durability) {
                    contact(shot->target);
                    // UNVERIFIED: deliver to the named target at captured-point arrival.
                    // The projectile's separate splash is still unmodelled.
                    direct[shot->target] = source->state.type_id;
                }
                if (elapsed >= data->toss_release_frame) return true;
                shot->flight.damaged.push_back(shot->target);
                return false;
            }
            auto& struck = shot->flight.damaged;
            std::array<std::vector<EntityId>, tick_partition_count> selected;
            result = executor.execute_phase("land-saber", tick_partition_count, [&](std::size_t part) {
                const auto range = partition_range(part, live.size());
                for (auto i = range.begin; i < range.end; ++i) {
                    const auto& unit = live[i];
                    const auto id = unit.state.entity_id;
                    if (!unit.durability || !is_hostile_to(source->state.owner, unit.state.owner)
                        || std::binary_search(struck.begin(), struck.end(), id)) continue;
                    Fixed x, y, gap;
                    if (math::try_subtract(unit.state.position.x, shot->position.x, x)
                        && math::try_subtract(unit.state.position.y, shot->position.y, y)
                        && math::try_length(math::Vec2{x, y}, gap) && gap <= data->radius) selected[part].push_back(id);
                }
            });
            if (!result) return false;
            const auto prior = struck.size();
            for (const auto& part : selected) for (const auto id : part) {
                contact(id);
                struck.push_back(id);
            }
            std::inplace_merge(struck.begin(), struck.begin() + static_cast<std::ptrdiff_t>(prior), struck.end());
            if (!arrived) return false;
            if (shot->returning) return true;
            shot->returning = true;
            return false;
        }
        if (auto* infected = std::get_if<session_detail::LandInfected>(&effect)) {
            if (!infected->remaining) return true; // rebuilt below only if observed again
            if (land->garrison_hiding(infected->victim)) return false;
            const auto* victim = session_detail::land_live_unit(live, infected->victim);
            const auto* data = land->content.attack(infected->source, AbilityKind::infection);
            if (!data || !victim || !victim->durability) return true;
            if (--infected->remaining == 0) return true;
            hits.push_back({infected->victim, {}, Fixed::from_raw(data->periodic_damage.raw() / logical_frames_per_second),
                {}, false, DamageKind::infection});
            const auto members = land->movement.members();
            std::array<std::vector<EntityId>, tick_partition_count> selected;
            result = executor.execute_phase("land-infection", tick_partition_count, [&](std::size_t part) {
                const auto range = partition_range(part, members.size());
                for (auto i = range.begin; i < range.end; ++i) {
                    const auto id = members[i].object;
                    if (infected_ids.contains(id) || land->garrison_hiding(id)) continue;
                    const auto* unit = session_detail::land_live_unit(live, id);
                    if (!unit || !unit->durability || unit->durability->hull <= Fixed{}) continue;
                    const auto* profile = combat.find(unit->state.type_id);
                    if (!profile || !profile->living_projectile_collision
                        || !special_type_matches(data->filter, unit->state.type_id, profile->category_bits)) continue;
                    Fixed dx, dy, dz;
                    if (math::try_subtract(unit->state.position.x, victim->state.position.x, dx)
                        && math::try_subtract(unit->state.position.y, victim->state.position.y, dy)
                        && math::try_subtract(unit->state.position.z, victim->state.position.z, dz)
                        && math::compare_squared_lengths(math::Vec3{dx, dy, dz}, math::Vec3{data->radius, {}, {}}) <= 0)
                        selected[part].push_back(id);
                }
            });
            if (!result) return false;
            for (const auto& part : selected) for (const auto id : part) exposed.try_emplace(id, infected->source);
            return false;
        }
        if (auto* walk = std::get_if<session_detail::LandWander>(&effect)) {
            const auto* unit = session_detail::land_live_unit(live, walk->unit);
            if (!unit) return true;
            const auto rule = land->content.wanderers.find(unit->state.type_id);
            if (rule == land->content.wanderers.end()) return true;
            if (tick < walk->next_visit) return false;
            walk->next_visit = tick + session_detail::land_indigenous_interval;
            // LR11-40: while the unit burns, its fire's service walks it every frame.
            if (land->garrison_hiding(walk->unit) || land->burning(walk->unit, unit->state.type_id, land->ongoing_effects)) return false;
            land_indigenous_walk(live, walk->unit, rule->second.can_stop, false);
            return false;
        }
        if (auto* fire = std::get_if<session_detail::LandBurning>(&effect)) {
            if (land->garrison_hiding(fire->unit)) return false;
            const auto* unit = session_detail::land_live_unit(live, fire->unit);
            if (!unit || !unit->durability) return true;
            const auto rule = land->content.burning.find(unit->state.type_id);
            if (rule == land->content.burning.end()) return true;
            // LR11-39/40: two services hurt the unit, neither with a source.
            if (tick >= fire->next_burn) {
                hits.push_back({fire->unit, {}, rule->second.damage_per_second, {}, false, DamageKind::fire});
                fire->next_burn = tick + land_burn_interval;
            }
            if (tick < fire->next_run) return false;
            hits.push_back({fire->unit, {}, Fixed::from_raw(rule->second.damage_per_second.raw() / logical_frames_per_second), {}, false,
                DamageKind::fire});
            fire->next_run = tick + (fire->every_frame ? 1U : land_burn_interval);
            fire->every_frame = true;
            if (rule->second.walks) land_indigenous_walk(live, fire->unit, rule->second.can_stop, true);
            return false;
        }
        if (auto* area = std::get_if<session_detail::LandAreaAttack>(&effect)) {
            const auto* source = session_detail::land_live_unit(live, area->caster);
            const auto* target = session_detail::land_live_unit(live, area->target);
            if (!source || !target) return true;
            const auto* data = land->content.attack(source->state.type_id, area->kind);
            const auto elapsed = tick - area->started;
            if (!data || elapsed >= data->duration) return true;
            const bool flame = area->kind == AbilityKind::flame_thrower;
            std::optional<LandFlameSpray> spray;
            if (flame) {
                Fixed dx, dy;
                if (!math::try_subtract(target->state.position.x, source->state.position.x, dx)
                    || !math::try_subtract(target->state.position.y, source->state.position.y, dy)) return true;
                // WLAB-61: losing range releases the caster before any spray damage.
                Fixed distance;
                if (!math::try_length(math::Vec2{dx, dy}, distance)
                    || land_ability_range(data->range, true, distance, weapon_range_limit(combat.find(source->state.type_id)),
                        detail::type_soft_radius(combat, &motion, target->state.type_id)) != AbilityRange::in_range) return true;
                if (elapsed == 0 && !aim_headings.empty()) {
                    const auto members = land->movement.members();
                    const auto body = std::lower_bound(members.begin(), members.end(), area->caster,
                        [](const auto& member, EntityId key) { return member.object < key; });
                    if (body == members.end() || body->object != area->caster) return true;
                    const auto aim = aim_headings[static_cast<std::size_t>(body - members.begin())];
                    if (aim && body->facing != *aim) {
                        area->started = tick + 1; // keep the full spray duration while turning
                        return false;
                    }
                }
                if (elapsed == 0) land->cue(LandAbilityCue::Moment::activated, area->kind, tick, *source, *source, area->target);
                // LR11-25 decrements the remaining time before checking the primary.
                spray = land_flame_spray(*data, {dx, dy}, elapsed + 1);
                if (!spray) return elapsed + 1 == data->duration;
            } else if ((elapsed + 1) % 5 != 0) return false; // Berserker damage service, WLAB-54
            std::array<std::vector<EntityId>, tick_partition_count> selected;
            result = executor.execute_phase("land-area-attack", tick_partition_count, [&](std::size_t part) {
                const auto range = partition_range(part, live.size());
                for (auto i = range.begin; i < range.end; ++i) {
                    const auto& unit = live[i];
                    const auto* profile = combat.find(unit.state.type_id);
                    if (!unit.durability || !profile || !is_hostile_to(source->state.owner, unit.state.owner)
                        || !special_type_matches(data->filter, unit.state.type_id, profile->category_bits)) continue;
                    Fixed dx, dy, distance;
                    if (!math::try_subtract(unit.state.position.x, source->state.position.x, dx)
                        || !math::try_subtract(unit.state.position.y, source->state.position.y, dy)) continue;
                    if (spray) {
                        if (!profile->living_projectile_collision || unit.durability->hull <= Fixed{}
                            || land->burning(unit.state.entity_id, unit.state.type_id, land->ongoing_effects)
                            || !std::binary_search(land->content.flame_models.begin(), land->content.flame_models.end(),
                                unit.state.type_id)
                            || !spray->covers({dx, dy}, unit.state.entity_id == area->target)) continue;
                    } else if (!math::try_length(math::Vec2{dx, dy}, distance) || distance > data->radius) continue;
                    selected[part].push_back(unit.state.entity_id);
                }
            });
            if (!result) return false;
            const auto amount = spray ? spray->amount : data->amount;
            for (const auto& part : selected) for (const auto id : part)
                hits.push_back({id, source->state.owner, amount, {}, flame, flame ? DamageKind::fire : DamageKind::unspecified});
            return elapsed + 1 == data->duration;
        }
        if (auto* strike = std::get_if<session_detail::LandMelee>(&effect)) {
            auto* source = session_detail::land_live_unit(live, strike->caster);
            if (!source) return true;
            const auto group = land->content.attacks.find(source->state.type_id);
            if (group == land->content.attacks.end() || strike->handler >= group->second.size()) return true;
            const auto& data = group->second[strike->handler];
            const auto elapsed = tick - strike->started;
            const auto damage = [&](const LiveUnit& victim) {
                const auto* health = health_profile(victim);
                Fixed total, share, amount;
                if (health && math::try_add(health->max_hull, health->max_shields, total)
                    && math::try_multiply(total, data.percentage, share) && math::try_add(share, data.amount, amount)
                    && amount > Fixed{}) hits.push_back({victim.state.entity_id, source->state.owner, amount, {}, false, data.damage_kind});
            };
            if (data.style != LandAttackStyle::sweep) {
                const auto* target = session_detail::land_live_unit(live, strike->target);
                if (!target || !target->durability) return true;
                strike->attached = data.style == LandAttackStyle::eat && elapsed >= data.attach_frame;
                if (elapsed < data.damage_frame) return false;
                damage(*target);
                if (data.style == LandAttackStyle::eat && source->durability && data.heal_amount > Fixed{}) {
                    const auto* health = health_profile(*source);
                    Fixed healed;
                    if (health && math::try_add(source->durability->hull, data.heal_amount, healed))
                        source->durability->hull = std::min(healed, health->max_hull);
                }
                return true;
            }
            if (elapsed < data.damage_frame) return false;
            const auto step = elapsed - data.damage_frame;
            const auto duration = std::max(1U, data.travel);
            if (step >= duration) return true;
            // WLAB-48: the last slice ends where its step lands, past the far edge when the width does not divide.
            // The loader keeps step x slices below twice the width.
            const auto pace = data.arc_step.raw() > 0 ? data.arc_step.raw() : data.arc_width.raw() / duration;
            const auto boundary = [&](std::uint64_t frame) {
                return pace * static_cast<std::int64_t>(frame) - data.arc_width.raw() / 2;
            };
            const auto low = boundary(step);
            const auto high = step + 1 == duration ? std::max(boundary(duration), data.arc_width.raw() - data.arc_width.raw() / 2)
                : boundary(step + 1);
            // WLAB-48 gathers out to one and a half times the authored radius; the ring is measured to the soft footprint.
            Fixed reach;
            if (!math::try_add(data.arc_max, Fixed::from_raw(data.arc_max.raw() / 2), reach))
                reach = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
            std::array<std::vector<std::size_t>, tick_partition_count> selected;
            result = executor.execute_phase("land-sweep", tick_partition_count, [&](std::size_t part) {
                const auto range = partition_range(part, live.size());
                for (auto i = range.begin; i < range.end; ++i) {
                    const auto& unit = live[i];
                    const auto* profile = combat.find(unit.state.type_id);
                    if (!unit.durability || !profile || !is_hostile_to(source->state.owner, unit.state.owner)
                        || !special_type_matches(data.filter, unit.state.type_id, profile->category_bits)) continue;
                    Fixed dx, dy, distance, delta;
                    if (!math::try_subtract(unit.state.position.x, source->state.position.x, dx)
                        || !math::try_subtract(unit.state.position.y, source->state.position.y, dy)
                        || !math::try_length(math::Vec2{dx, dy}, distance) || distance > reach) continue;
                    Fixed gap;
                    if (!math::try_subtract(distance, detail::type_soft_radius(combat, &motion, unit.state.type_id), gap)
                        || gap < data.arc_min || gap > data.arc_max) continue;
                    const auto bearing = math::atan2_turn(dy, dx);
                    if (!bearing || !math::try_subtract(bearing.value(), strike->facing, delta)) continue;
                    // Positive bearings are left of the caster. The first slice starts negative.
                    const auto angle = math::wrap_turn(delta).raw() * (data.reverse_sweep ? 1 : -1);
                    if (angle >= low && (angle < high || (step + 1 == duration && angle == high))) selected[part].push_back(i);
                }
            });
            if (!result) return false;
            for (const auto& part : selected) for (const auto index : part) damage(live[index]);
            return step + 1 == duration;
        }
        auto* quake = std::get_if<session_detail::LandEarthquake>(&effect);
        if (auto* hold = quake ? &quake->channel : std::get_if<session_detail::LandTelekinesis>(&effect)) {
            const auto* source = session_detail::land_live_unit(live, hold->caster);
            const auto* target = session_detail::land_live_unit(live, hold->target);
            if (!source || !target || !target->durability) return true;
            if (quake && (source->state.order.kind != OrderKind::attack || source->state.order.target != hold->target)) return true;
            const auto* attack = land->content.attack(source->state.type_id, quake ? AbilityKind::none : AbilityKind::force_telekinesis);
            if (!attack || !attack->interval) return true;
            if (tick < hold->next_damage) return false;
            const auto* profile = health_profile(*target);
            Fixed total, share, amount;
            if (!profile || !math::try_add(profile->max_hull, profile->max_shields, total)
                || !math::try_multiply(total, attack->percentage, share)
                || !math::try_add(share, attack->amount, amount) || amount <= Fixed{}) return true;
            hits.push_back({hold->target, source->state.owner, amount});
            land->cue(LandAbilityCue::Moment::damaged, quake ? AbilityKind::none : AbilityKind::force_telekinesis, tick, *source, *target);
            hold->next_damage = tick + attack->interval;
            return false;
        }
        if (const auto* bolt = std::get_if<session_detail::LandLightning>(&effect))
            return tick >= bolt->finish || !session_detail::land_live_unit(live, bolt->caster);
        if (const auto* stunned = std::get_if<session_detail::LandStunned>(&effect))
            return tick >= stunned->until || !session_detail::land_live_unit(live, stunned->unit);
        auto* ordinary = std::get_if<session_detail::LandStunWave>(&effect);
        auto* blast = std::get_if<session_detail::LandStunBlast>(&effect);
        const bool stun = ordinary || blast;
        auto* drain = std::get_if<session_detail::LandDrain>(&effect);
        auto* wave = ordinary ? &ordinary->wave : blast ? &blast->wave : drain ? &drain->victims : std::get_if<session_detail::LandWhirlwind>(&effect);
        if (!wave) return false;
        auto* source = session_detail::land_live_unit(live, wave->caster);
        if (!source) return true;
        const auto kind = stun ? (blast ? AbilityKind::area_effect_stun : AbilityKind::stun)
            : drain ? AbilityKind::drain_life : AbilityKind::force_whirlwind;
        const bool charged = drain && drain->charged;
        if (charged && drain->ready) return tick >= drain->ready;
        const auto* attack = land->content.attack(source->state.type_id, kind, charged);
        // WLAB-55: a directed drain that ends leaves its caster resting for the authored time.
        const auto rest = [&] {
            wave->damaged.clear();
            drain->ready = tick + attack->charge_frames;
            return false;
        };
        // The order that brought the caster here is no newer than the drain. Only a later one ends it.
        const auto& order = source->state.order;
        if (charged && attack && order.issued_tick > wave->started && (order.kind == OrderKind::move
            || order.kind == OrderKind::attack_move || order.kind == OrderKind::stop)) return rest();
        if (!attack || attack->radius <= Fixed{} || (!stun && attack->amount <= Fixed{})) return true;
        const auto elapsed = tick - wave->started + 1;
        Fixed radius = attack->radius;
        if (elapsed < attack->travel && !math::try_multiply(attack->radius,
                Fixed::from_ratio(static_cast<std::int64_t>(elapsed), attack->travel).value(), radius)) return true;
        // A partition only reads the last wave front. Merge in roster order so worker
        // scheduling cannot change the hit journal or the saved victim list.
        std::array<std::vector<EntityId>, tick_partition_count> victims;
        if (!drain || elapsed == 1) result = executor.execute_phase("land-attack-wave", tick_partition_count, [&](std::size_t part) {
            const auto range = partition_range(part, live.size());
            for (auto i = range.begin; i < range.end; ++i) {
                const auto& unit = live[i];
                const auto id = unit.state.entity_id;
                if (!unit.durability || !is_hostile_to(source->state.owner, unit.state.owner)
                    || std::binary_search(wave->damaged.begin(), wave->damaged.end(), id)) continue;
                const auto* profile = combat.find(unit.state.type_id);
                if (!blast && stun && !std::binary_search(land->content.stunnable_types.begin(),
                        land->content.stunnable_types.end(), unit.state.type_id)) continue;
                if (!blast && !special_type_matches(attack->filter, unit.state.type_id, profile ? profile->category_bits : 0)) continue;
                Fixed dx, dy, distance;
                if (!math::try_subtract(unit.state.position.x, source->state.position.x, dx)
                    || !math::try_subtract(unit.state.position.y, source->state.position.y, dy)
                    || !math::try_length(math::Vec2{dx, dy}, distance) || distance > radius) continue;
                victims[part].push_back(id);
            }
        });
        if (!result) return false;
        const auto previous = wave->damaged.size();
        for (const auto& part : victims) for (const auto id : part) {
            if (drain && attack->max_victims && wave->damaged.size() >= attack->max_victims) break;
            if (blast) {
                // LR11-10/11: collect once, before the stun eligibility and type gates.
                auto* victim = session_detail::land_live_unit(live, id);
                if (victim->abilities && victim->abilities->stealth_on) {
                    clear_stealth(*victim);
                    land->stun_reveals.insert(id);
                }
                const auto type = victim->state.type_id;
                const auto& terrain = land->occupancy.terrain();
                const auto& water = terrain.water(); // WLEN-33: dry maps can still store a plane height.
                const auto& sinks = land->content.destroy_stunned_over_water;
                if (water && water->mode != 0 && std::binary_search(sinks.begin(), sinks.end(), type)) {
                    const auto& pos = victim->state.position;
                    const auto ground = terrain.height_at(pos.x, pos.y);
                    Fixed depth;
                    if (ground && math::try_subtract(water->height, *ground, depth) && depth.raw() > Fixed::scale / 2)
                        hits.push_back({id, source->state.owner, Fixed::from_raw(999999 * Fixed::scale)});
                }
                wave->damaged.push_back(id);
                const auto* profile = combat.find(type);
                const auto& types = land->content.stunnable_types;
                if (std::binary_search(types.begin(), types.end(), type)
                    && special_type_matches(attack->filter, type, profile ? profile->category_bits : 0))
                    stuns[id] = tick + attack->duration;
                continue;
            }
            if (stun) stuns[id] = tick + attack->duration;
            else if (!drain) hits.push_back({id, source->state.owner, attack->amount, {}, false, DamageKind::force_whirlwind});
            wave->damaged.push_back(id);
        }
        if (drain) {
            if (charged && elapsed == 1) std::sort(wave->damaged.begin(), wave->damaged.end());
            // WLAB-55: a cast retains its initial victims. Later arrivals do not replace losses. Only the directed form
            // retests the radius, and one victim beyond it ends the whole drain. The first hit is in the starting frame.
            bool escaped = false;
            const auto* health = attack->heal && source->durability ? health_profile(*source) : nullptr;
            std::erase_if(wave->damaged, [&](EntityId id) {
                const auto* victim = session_detail::land_live_unit(live, id);
                if (!victim || !victim->durability) return true;
                if (escaped) return false;
                if (charged && !land_drain_distance(*attack, source->state.position, *victim)) { escaped = true; return false; }
                // WLAB-55: the charged form's damage is force lightning; the other form's kind has no documented name.
                hits.push_back({id, source->state.owner, attack->amount, {}, false,
                    charged ? DamageKind::force_lightning : DamageKind::unspecified});
                if (health && source->durability->hull < health->max_hull) {
                    Fixed healed;
                    source->durability->hull = math::try_add(source->durability->hull, attack->amount, healed)
                        ? std::min(healed, health->max_hull) : health->max_hull;
                }
                return false;
            });
            if (!escaped && !wave->damaged.empty() && elapsed < attack->duration) return false;
            return charged ? rest() : true;
        }
        std::inplace_merge(wave->damaged.begin(), wave->damaged.begin() + static_cast<std::ptrdiff_t>(previous),
            wave->damaged.end());
        return elapsed >= attack->travel;
    };
    // These visits advance clocks and projectile positions. Compact retained effects in
    // activation order without mutating through a removal predicate.
    auto& ongoing = land->ongoing_effects;
    auto retained = ongoing.begin();
    for (auto it = ongoing.begin(); it != ongoing.end(); ++it) {
        if (service_attack(*it)) continue;
        if (it != retained) *retained = std::move(*it);
        ++retained;
    }
    ongoing.erase(retained, ongoing.end());
    // WLEN-46: a unit with the indigenous behaviour gets its wandering service when it first stands in the battle; the first
    // visit is a synchronized 0 to 29 frames later.
    if (!land->content.wanderers.empty()) {
        std::set<EntityId> walking;
        for (const auto& effect : ongoing)
            if (const auto* walk = std::get_if<session_detail::LandWander>(&effect)) walking.insert(walk->unit);
        for (const auto& unit : live) {
            const auto id = unit.state.entity_id;
            if (!land->content.wanderers.contains(unit.state.type_id) || walking.contains(id)) continue;
            CombatRandom random(setup.seed, tick, id, session_detail::land_indigenous_slot);
            ongoing.emplace_back(session_detail::LandWander{
                id, tick + random.uniform(0, static_cast<std::uint32_t>(session_detail::land_indigenous_interval - 1))});
        }
    }
    for (const auto& [id, type] : exposed) {
        if (direct.contains(id)) continue;
        const auto* data = land->content.attack(type, AbilityKind::infection);
        const auto previous = pending_exposure.find(id);
        const auto count = previous != pending_exposure.end() && previous->second.observed + 1 == tick
            ? previous->second.exposure + 1U : 0U;
        if (count >= data->interval) direct.emplace(id, type);
        else land->ongoing_effects.emplace_back(session_detail::LandInfected{id, type, 0, count, tick});
    }
    for (auto& effect : land->ongoing_effects) {
        auto* active = std::get_if<session_detail::LandInfected>(&effect);
        if (!active || !active->remaining) continue;
        const auto refresh = direct.find(active->victim);
        if (refresh == direct.end()) continue;
        active->source = refresh->second;
        active->remaining = land->content.attack(active->source, AbilityKind::infection)->duration;
        active->observed = tick;
        direct.erase(refresh);
    }
    for (const auto& [id, type] : direct)
        land->ongoing_effects.emplace_back(session_detail::LandInfected{
            id, type, land->content.attack(type, AbilityKind::infection)->duration, 0, tick});
    if (!stuns.empty()) {
        // WST-06: a stun ends a cloak only while it hides the unit, with the 0.3 s fade.
        for (const auto& entry : stuns) {
            auto* victim = session_detail::land_live_unit(live, entry.first);
            if (victim && victim->abilities && victim->abilities->stealth_on
                && stealth_invisible(*victim->abilities, tick, abilities.find(victim->state.type_id))) {
                clear_stealth(*victim);
                land->quick_reveals.insert(entry.first);
            }
        }
        for (auto& effect : land->ongoing_effects) if (auto* active = std::get_if<session_detail::LandStunned>(&effect)) {
            const auto found = stuns.find(active->unit);
            if (found == stuns.end()) continue;
            active->until = found->second;
            stuns.erase(found);
        }
        for (const auto& [id, until] : stuns)
            land->ongoing_effects.emplace_back(session_detail::LandStunned{id, until});
    }
    return result;
}

// WLAB-09, WAB-03: every tick, the abilities whose time limit is up end and start their recharge, in ascending unit id
// (the roster is sorted). Each ending is announced to the kind's effect so it can undo what the switch-on did. Serial: the
// work is one test per unit that holds an ability, and the effect calls are ordered side effects.
void TacticalSession::Impl::land_ability_service(std::vector<LiveUnit>& live, std::vector<EntityId>& flares) {
    const auto tick = completed_tick;
    const auto* effects = land->content.ability_effects.get();
    std::vector<std::uint8_t> was_active;
    const auto expire = [&](LiveUnit& unit) {
        if (!unit.abilities) return;
        const auto* profile = abilities.find(unit.state.type_id);
        if (profile == nullptr) return;
        auto& state = *unit.abilities;
        was_active.assign(state.slots.size(), 0);
        bool any = false;
        for (std::size_t index = 0; index < state.slots.size(); ++index) {
            was_active[index] = state.slots[index].active ? 1 : 0;
            any = any || state.slots[index].active;
        }
        if (state.stealth_on) {
            // WLAB-31, WLAB-58: Force disabling ends the Force cloak with its own fade; the countdown runs on.
            const auto force = ability_slot(*profile, AbilityKind::force_cloak);
            if (force && state.slots[*force].active && land_force_disabled(unit.state.entity_id, tick)) {
                clear_stealth(unit);
            } else if (state.stealth_end && tick >= state.stealth_end) clear_stealth(unit);
            else detect_stealth(unit, live, tick);
        }
        if (!any) return;
        const auto changed = expire_abilities(*profile, state, tick);
        if (!changed.changed) return;
        for (std::size_t index = 0; index < state.slots.size() && index < profile->abilities.size(); ++index) {
            if (!was_active[index] || state.slots[index].active) continue;
            const auto& ability = profile->abilities[index];
            if (ability.kind == AbilityKind::shield_flare && ability.shield_flare) flares.push_back(unit.state.entity_id);
            if (ability.kind == AbilityKind::barrage) state.slots[index].position.reset();
            if (ability.kind == AbilityKind::maximum_firepower) state.slots[index].target = invalid_entity_id;
            if (!ability.recharge_at_activation)
                state.slots[index].ready_tick = tick + land_recharge(live, unit, ability);
            if (ability.kind == AbilityKind::self_destruct && ability.land_payload)
                land->ongoing_effects.emplace_back(session_detail::LandCharge{unit.state.owner, unit.state.type_id,
                    unit.state.entity_id, {}, session_detail::ChargeTrigger::timer, tick, tick, tick, {},
                    ability.kind, unit.state.entity_id});
            if ((ability.kind == AbilityKind::stealth || ability.kind == AbilityKind::force_cloak) && !state.stealth_end)
                clear_stealth(unit);
            if (ability.kind == AbilityKind::spread_out || ability.kind == AbilityKind::power_to_weapons)
                refresh_land_mode(unit, live);
            if (ability.kind == AbilityKind::spread_out && land->content.spread_out_spacing) {
                const auto squads = land->movement.squads();
                const auto squad = std::ranges::find(squads, unit.state.entity_id, &LandMovingSquad::object);
                if (squad != squads.end()) static_cast<void>(land->movement.rebuild_rows(
                    static_cast<std::size_t>(squad - squads.begin()), math::Fixed::from_raw(math::Fixed::scale)));
            }
            if (ability.kind == AbilityKind::hunt || ability.kind == AbilityKind::lure) {
                for (const auto& member : land->movement.members())
                    if (member.object == unit.state.entity_id) release_squad_target(*land, live, member.squad, false, tick);
            }
            if (const auto* effect = effects ? effects->find(ability.kind) : nullptr)
                effect->switched(AbilityUse{unit.state.entity_id, profile->abilities[index].kind, tick, invalid_entity_id,
                    std::nullopt, nullptr, &profile->abilities[index], nullptr}, false);
        }
    };

    // WLAB-09: retained slots keep their deadlines even when the holder cannot fire. Merge only due
    // holders by id before combat copies structure shooters (LC-101).
    std::vector<LiveUnit*> due;
    for (auto& [id, entry] : land->garrison_entries) {
        if (!entry.detached) continue;
        for (auto& unit : entry.hidden) {
            if (!unit.abilities) continue;
            const auto& slots = unit.abilities->slots;
            if (std::any_of(slots.begin(), slots.end(), [tick](const auto& slot) {
                    return slot.active && slot.expires_tick != 0 && slot.expires_tick <= tick;
                })) due.push_back(&unit);
        }
    }
    if (due.empty()) {
        for (auto& unit : live) expire(unit);
        return;
    }
    std::sort(due.begin(), due.end(), [](const LiveUnit* a, const LiveUnit* b) {
        return a->state.entity_id < b->state.entity_id;
    });
    auto next = due.begin();
    for (auto& unit : live) {
        while (next != due.end() && (*next)->state.entity_id < unit.state.entity_id) expire(**next++);
        expire(unit);
    }
    while (next != due.end()) expire(**next++);
}

core::Result<void> TacticalSession::Impl::land_instant_recharge(std::vector<LiveUnit>& live, const std::span<const PlayerId> players,
    const PartitionExecutor& executor) {
    const auto tick = completed_tick;
    const auto done = executor.execute_phase("land-instant-recharge", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, live.size());
        for (auto index = range.begin; index < range.end; ++index) instant_recharge(live[index], players, tick);
    });
    if (!done) return core::Result<void>::failure(done.error());
    // The few units inside a host keep their own countdowns (WLAB-09).
    for (auto& [id, entry] : land->garrison_entries) for (auto& unit : entry.hidden) instant_recharge(unit, players, tick);
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical
