#include "eawr/sim/galactic/control.hpp"

#include "encoding.hpp"
#include "session_impl.hpp"
#include "fleet_contents.hpp"
#include "native_control_admission.hpp"
#include "observer_internal.hpp"
#include "../replay_internal.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <map>
#include <stdexcept>
#include <limits>
#include <set>
#include <tuple>

namespace eawr::sim::galactic {
namespace {
using math::Fixed;
constexpr Fixed one = Fixed::from_raw(Fixed::scale);
constexpr Fixed five = Fixed::from_raw(5 * Fixed::scale);
// CGS-17: the real planet duration consumer enables this hard-coded aggregate minimum.
const Fixed minimum_transition_multiplier = Fixed::from_decimal("0.01").value();
template<class T> core::Result<T> invalid(const std::string& message) {
    return core::Result<T>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, message));
}
template<class T, class Key> const T* find_row(const std::vector<T>& rows, const auto key, Key get) {
    const auto it = std::lower_bound(rows.begin(), rows.end(), key,
        [&](const T& row, const auto value) { return get(row) < value; });
    return it != rows.end() && get(*it) == key ? &*it : nullptr;
}
std::vector<std::uint8_t> built_structure_receipt(bool add, PlanetId planet,
    const TacticalBuiltStructure& record, PlayerId holder) {
    std::vector<std::uint8_t> bytes;
    detail::put_u8(bytes, add ? 1 : 2); detail::put_u64(bytes, planet); detail::put_u64(bytes, record.type);
    detail::put_i64(bytes, record.position.x.raw()); detail::put_i64(bytes, record.position.y.raw()); detail::put_i64(bytes, record.position.z.raw());
    detail::put_u32(bytes, record.enable_level); detail::put_u32(bytes, record.owner); detail::put_u32(bytes, holder);
    return bytes;
}
void fix_built_structures(std::vector<TacticalBuiltStructure>& records, PlayerId winner) {
    // WGM-187: remove backwards; winning values and build order remain intact.
    for (std::size_t i = records.size(); i > 0; --i)
        if (records[i - 1].owner != winner) records.erase(records.begin() + static_cast<std::ptrdiff_t>(i - 1));
}
bool allied(const PoliticalControlSetup& s, PlayerId a, PlayerId b) {
    const auto* relation = find_row(s.relations, std::pair{a, b},
        [](const auto& row) { return std::pair{row.player, row.other}; });
    return relation && relation->allied;
}
const ControlType* type(const PoliticalControlSetup& s, TypeId id) {
    return find_row(s.types, id, [](const auto& row) { return row.type; });
}
std::uint32_t landed_count(const ControlPlanet& surface, const std::map<EntityId, CensusObject>& actors) {
    return session_detail::native_landed_count(surface, actors);
}

std::vector<FleetMember> flattened(std::span<const FleetMember> members, const MovementSetup* movement) {
    std::vector<FleetMember> pending(members.rbegin(), members.rend()), result;
    while (!pending.empty()) {
        const auto member = pending.back(); pending.pop_back();
        const auto* contents = movement ? find_row(movement->contents, member.id,
            [](const auto& row) { return row.container; }) : nullptr;
        if (contents) pending.insert(pending.end(), contents->children.rbegin(), contents->children.rend());
        else result.push_back(member);
    }
    return result;
}
bool skips(const PoliticalControlSetup& s, const std::vector<FleetMember>& members) {
    // WGM-38 / WGM-C03: stealth is the same live combat-skip predicate here.
    return !members.empty() && std::all_of(members.begin(), members.end(),
        [&](const auto& member) { const auto* t = type(s, member.type); return t && t->stealth; });
}
std::vector<FleetMember> live_breakdown(const PoliticalControlSetup& s,
    const std::span<const FleetMember> members, const MovementSetup* movement) {
    auto rows = flattened(members, movement);
    std::erase_if(rows, [&](const auto& row) { return std::binary_search(s.absent_forces.begin(), s.absent_forces.end(), row.id); });
    return rows;
}
template<class T, class Key> bool ordered(const std::vector<T>& rows, Key get) {
    for (std::size_t i = 1; i < rows.size(); ++i) if (!(get(rows[i - 1]) < get(rows[i]))) return false;
    return true;
}
} // namespace

core::Result<PlayerId> orbital_occupation(const PoliticalControlSetup* control, const PlanetId planet,
    const std::span<const Fleet> fleets, const MovementSetup* movement, const std::span<const CensusObject> actors) {
    if (control) if (const auto* row = find_row(control->planets, planet, [](const auto& p) { return p.planet; }))
        if (row->starbase.owner) return core::Result<PlayerId>::success(row->starbase.owner);
    const Fleet* ordinary = nullptr;
    const Fleet* stealth = nullptr;
    for (const auto& fleet : fleets) {
        if (fleet.orbit != planet || fleet.motion.transit || fleet.orbit_slot > 2) continue;
        const auto members = control ? live_breakdown(*control, fleet.members, movement) : flattened(fleet.members, movement);
        if (members.empty()) continue;
        const auto skip = !actors.empty() ? fleet_combat_skip(fleet, actors, movement)
            : core::Result<bool>::success(control ? skips(*control, members)
                : movement && std::all_of(members.begin(), members.end(), [&](const auto& member) {
                    const auto* profile = find_row(movement->types, member.type, [](const auto& t) { return t.type; });
                    return profile && profile->skips_combat;
                }));
        if (!skip) return core::Result<PlayerId>::failure(skip.error());
        auto& first = skip.value() ? stealth : ordinary;
        if (!first || fleet.motion.orbit_entry < first->motion.orbit_entry) first = &fleet;
    }
    const auto* occupied = ordinary ? ordinary : stealth;
    return core::Result<PlayerId>::success(occupied ? occupied->owner : 0);
}

bool erase_control_actor(PoliticalControlSetup& inputs, EntityId actor) {
    return std::erase_if(inputs.ability_sources, [actor](const auto& row) { return row.actor == actor; }) != 0;
}
bool update_control_actor(PoliticalControlSetup& inputs, const CensusObject& actor) {
    if (inputs.ability_types.empty() && inputs.ability_sources.empty()) return false;
    std::vector<ControlAbilitySource> desired;
    const auto* profile = find_row(inputs.ability_types, actor.current_type, [](const auto& row) { return row.type; });
    if (profile && actor.planet && !actor.dead && !actor.delete_pending) {
        for (std::size_t i = 0; i < profile->abilities.size(); ++i)
            if (profile->abilities[i].enabled)
                desired.push_back({actor.planet, actor.id, actor.current_type, static_cast<std::uint32_t>(i), actor.owner});
    }
    std::vector<ControlAbilitySource> previous;
    for (const auto& row : inputs.ability_sources) if (row.actor == actor.id) previous.push_back(row);
    if (previous == desired) return false;
    erase_control_actor(inputs, actor.id);
    inputs.ability_sources.insert(inputs.ability_sources.end(), desired.begin(), desired.end());
    std::sort(inputs.ability_sources.begin(), inputs.ability_sources.end(), [](const auto& a, const auto& b) {
        return std::tuple{a.planet, a.actor, a.ability} < std::tuple{b.planet, b.actor, b.ability};
    });
    return true;
}
void GalacticSession::Impl::refresh_control_actor(const CensusObject& actor) {
    if (control && update_control_actor(*control, actor)) dirty[static_cast<std::size_t>(StateSection::control)] = true;
}
void GalacticSession::Impl::lose_control_actor(EntityId actor) {
    if (control && erase_control_actor(*control, actor)) dirty[static_cast<std::size_t>(StateSection::control)] = true;
}

core::Result<bool> has_ground_capability(const PoliticalControlSetup& inputs,
    FleetMember object, const MovementSetup* movement) {
    if (!object.id) return core::Result<bool>::success(false);
    if (inputs.ground_capability_types.empty()) {
        const auto* legacy = type(inputs, object.type);
        if (!legacy) return invalid<bool>("ground capability requires a bound current type");
        return core::Result<bool>::success(legacy->ground_capable);
    }
    const auto fact = [&](TypeId id) {
        return find_row(inputs.ground_capability_types, id, [](const auto& row) { return row.type; });
    };
    const auto* current = fact(object.type);
    if (!current) return invalid<bool>("ground capability requires sourced current-type facts");
    if (!current->transport || current->stays_in_transport) return core::Result<bool>::success(false);
    const auto* contents = movement ? find_row(movement->contents, object.id,
        [](const auto& row) { return row.container; }) : nullptr;
    if (!contents) return core::Result<bool>::success(false);
    for (const auto& payload : contents->children) {
        if (!payload.id) continue;
        const auto* source = fact(payload.type);
        if (!source) return invalid<bool>("ground capability requires sourced direct-payload facts");
        if (source->combat_power.raw() > 0 && !source->stays_in_transport)
            return core::Result<bool>::success(true);
    }
    return core::Result<bool>::success(false);
}

core::Result<bool> can_land_transport(const PoliticalControlSetup& control,
    const FleetControlSetup& fleet_control, PlayerId player, PlayerId planet_owner,
    FleetMember member, const MovementSetup* movement) {
    const auto* trait = find_row(fleet_control.types, member.type, [](const auto& row) { return row.type; });
    if (!member.id || !trait || !trait->transport || !type(control, member.type))
        return core::Result<bool>::success(false);
    // GGS-11: noncombat passengers can live on allied ground without entering a land battle.
    if (allied(control, player, planet_owner)) return core::Result<bool>::success(true);
    return has_ground_capability(control, member, movement);
}

PlayerId surface_ground_holder(const PoliticalControlSetup& control, PlanetId planet) {
    const auto* surface = find_row(control.planets, planet, [](const auto& row) { return row.planet; });
    if (!surface) return 0;
    return surface->ground_base.level ? surface->ground_base.owner
        : (surface->landed.empty() ? 0 : surface->landed.front().owner);
}

bool surface_defended_against(const PoliticalControlSetup& control, PlayerId player, PlanetId planet,
    const MovementSetup* movement) {
    const auto* surface = find_row(control.planets, planet, [](const auto& row) { return row.planet; });
    if (!surface) return false;
    if (surface->ground_base.level) return !allied(control, player, surface->ground_base.owner);
    for (const auto& force : surface->landed) {
        if (std::binary_search(control.absent_forces.begin(), control.absent_forces.end(), force.id)) continue;
        const auto capable = has_ground_capability(control, {force.id, force.type}, movement);
        // Missing provider facts must not turn a hostile defended surface into a direct landing.
        if (!capable || capable.value()) return !allied(control, player, force.owner);
    }
    return false;
}

namespace {
// Admission is computed before the surface or fleet is changed. The strict form
// is for an explicit selection; the whole-fleet form retains fleet order and
// skips ineligible members, stopping at the surface capacity.
GalacticRejectReason select_landing_members(const PoliticalControlSetup& control,
    const FleetControlSetup& fleet_control, const MovementSetup* movement,
    PlayerId player, PlayerId planet_owner, std::span<const FleetMember> members, std::size_t available, bool strict,
    std::vector<FleetMember>& landing) {
    if (strict && members.size() > available) return GalacticRejectReason::resource_limit;
    std::set<EntityId> seen;
    for (const auto& member : members) {
        if (strict && !seen.insert(member.id).second) return GalacticRejectReason::invalid_membership;
        if (landing.size() < available) {
            auto qualified = can_land_transport(control, fleet_control, player, planet_owner, member, movement);
            if (!qualified) return GalacticRejectReason::unknown_value;
            if (qualified.value()) { landing.push_back(member); continue; }
        }
        if (strict) return GalacticRejectReason::invalid_membership;
    }
    if (landing.empty()) return available ? GalacticRejectReason::invalid_membership : GalacticRejectReason::resource_limit;
    return GalacticRejectReason::none;
}
} // namespace

core::Result<void> validate_control_setup(const GalacticSetup& setup) {
    if (!setup.control) return core::Result<void>::success();
    const auto& s = *setup.control;
    if (s.change_seconds.raw() <= 0 || s.max_ground_forces == 0 || s.max_ground_forces > galactic_max_objects
        || s.players.size() != setup.players.size() || s.planets.size() != setup.planets.size()
        || s.routes.size() != setup.routes.size() || (!s.state.empty() && s.state.size() != s.planets.size())
        || s.types.size() > galactic_max_objects || s.captured_types.size() > galactic_max_objects)
        return invalid<void>("invalid political control counts or authored constants");
    if (!ordered(s.types, [](const auto& r) { return r.type; })
        || !ordered(s.relations, [](const auto& r) { return std::pair{r.player, r.other}; })
        || !ordered(s.captured_types, [](const auto& r) { return std::pair{r.player, r.type}; }))
        return invalid<void>("political control tables must be in canonical order");
    if (s.absent_forces.size() > galactic_max_objects || !ordered(s.absent_forces, [](auto id) { return id; })
        || std::any_of(s.absent_forces.begin(), s.absent_forces.end(), [](auto id) { return id == 0; }))
        return invalid<void>("invalid absent control roster");
    const auto known = [&](PlayerId id) {
        return find_row(setup.players, id, [](const auto& r) { return r.player_id; }) != nullptr;
    };
    if (s.alignment_modifiers.size() > galactic_max_objects
        || !ordered(s.alignment_modifiers, [](const auto& r) { return std::pair{r.planet, r.player}; }))
        return invalid<void>("invalid alignment transition table");
    for (const auto& row : s.alignment_modifiers)
        if (!known(row.player) || !find_row(setup.planets, row.planet, [](const auto& r) { return r.id; }))
            return invalid<void>("unbound alignment transition input");
    if (s.ability_types.size() > galactic_max_objects || s.ability_sources.size() > galactic_max_objects
        || !ordered(s.ability_types, [](const auto& r) { return r.type; })
        || !ordered(s.ability_sources, [](const auto& r) { return std::tuple{r.planet, r.actor, r.ability}; })
        || (!s.ability_sources.empty() && !setup.census))
        return invalid<void>("automatic political abilities require canonical profiles and live actors");
    std::size_t ability_count{};
    for (const auto& profile : s.ability_types) {
        if (!profile.type || !type(s, profile.type) || profile.abilities.empty())
            return invalid<void>("invalid automatic political ability type");
        ability_count += profile.abilities.size();
        for (const auto& ability : profile.abilities)
            // WGM-197: the authored time reduction is a direct multiplier in [0, 1); 0.25 is captured (WGM-U11).
            if (ability.multiplier < Fixed{} || ability.multiplier >= one)
                return invalid<void>("invalid automatic political transition multiplier");
    }
    if (ability_count > galactic_max_objects) return invalid<void>("political ability profiles exceed object budget");
    for (const auto& source : s.ability_sources) {
        const auto* profile = find_row(s.ability_types, source.type, [](const auto& r) { return r.type; });
        const auto* actor = setup.census ? find_row(setup.census->objects, source.actor, [](const auto& r) { return r.id; }) : nullptr;
        if (!profile || source.ability >= profile->abilities.size() || !profile->abilities[source.ability].enabled
            || !actor || actor->current_type != source.type || actor->planet != source.planet || !source.planet
            || actor->owner != source.owner || actor->dead || actor->delete_pending || !known(source.owner)
            || !find_row(setup.planets, source.planet, [](const auto& r) { return r.id; }))
            return invalid<void>("political ability source differs from live actor presence");
    }
    std::size_t neutrals = 0;
    for (std::size_t i = 0; i < s.players.size(); ++i) {
        if (s.players[i].player != setup.players[i].player_id || s.players[i].faction != setup.players[i].faction_id
            || (s.players[i].neutral && s.players[i].playable))
            return invalid<void>("political control player table differs from galaxy");
        if (s.players[i].neutral) ++neutrals;
    }
    // A neutral faction beyond the first is a player that owns nothing (CGS-24); the root neutral is the first.
    if (neutrals < 1 || s.relations.size() != s.players.size() * s.players.size())
        return invalid<void>("control requires a neutral player and complete relation inputs");
    for (const auto& r : s.relations) if (!known(r.player) || !known(r.other) || (r.player == r.other && !r.allied))
        return invalid<void>("invalid political relation");
    for (const auto& t : s.types) if (t.type == 0 || t.political_control > 1
        || (t.signed_political_control && (*t.signed_political_control < std::numeric_limits<std::int64_t>::min() / Fixed::scale
            || *t.signed_political_control > std::numeric_limits<std::int64_t>::max() / Fixed::scale)))
        return invalid<void>("orbital political control must be zero or one");
    if (!s.ground_capability_types.empty()) {
        if (s.ground_capability_types.size() != s.types.size()) return invalid<void>("ground capability facts must cover every control type");
        for (std::size_t i = 0; i < s.types.size(); ++i) {
            const auto& fact = s.ground_capability_types[i];
            // A validation bound on the raw Fixed value (24 fractional bits) (2^26 in value, far above any stock power), not a limit taken from
            // authored values: mods author combat power well above the stock range.
            constexpr std::int64_t power_headroom = std::int64_t{1} << 50;
            if (fact.type != s.types[i].type || fact.combat_power.raw() < -power_headroom
                || fact.combat_power.raw() > power_headroom) return invalid<void>("invalid ground capability current-type facts");
        }
    }
    std::set<EntityId> identities;
    for (const auto& p : setup.planets) identities.insert(p.id);
    for (const auto& r : setup.routes) identities.insert(r.id);
    for (const auto& f : setup.fleets) {
        identities.insert(f.id);
        for (const auto& m : f.members) identities.insert(m.id);
        for (const auto& m : flattened(f.members, setup.movement ? &*setup.movement : nullptr))
            if (!type(s, m.type)) return invalid<void>("missing live orbital political type");
    }
    if (setup.fleet_control) for (const auto& u : setup.fleet_control->detached_units) {
        identities.insert(u.member.id);
        for (const auto& m : flattened(std::span(&u.member, 1), setup.movement ? &*setup.movement : nullptr))
            if (!type(s, m.type)) return invalid<void>("missing detached political type for future attachment");
    }
    if (setup.movement) for (const auto& c : setup.movement->contents) for (const auto& m : c.children) identities.insert(m.id);
    std::size_t nested_count = identities.size();
    Fixed denominator{}, delta{};
    if (!math::try_multiply(s.change_seconds, Fixed::from_raw(30 * Fixed::scale), denominator)
        || !math::try_divide(one, denominator, delta) || delta.raw() <= 0)
        return invalid<void>("political transition duration is outside fixed-point service range");
    for (std::size_t i = 0; i < s.planets.size(); ++i) {
        const auto& p = s.planets[i];
        if (p.planet != setup.planets[i].id || p.type == 0 || p.leaning.raw() < 0
            || p.special_control.size() > 3
            || (p.leaning.raw() > 0 && !known(p.leaning_player))
            || (p.ground_base.level && !known(p.ground_base.owner))
            || (p.starbase.level && !known(p.starbase.owner))
            || p.ground_base.level > 5
            || !ordered(p.ground_layout, [](const auto& r) { return r.object; })
            || !ordered(p.caps, [](const auto& r) { return r.player; })
            || !ordered(p.transition_modifiers, [](const auto& r) { return std::pair{r.category, r.source}; }))
            return invalid<void>("invalid planet political presence or modifier input");
        for (const auto owner : p.production_owner) if (owner && !known(owner)) return invalid<void>("unknown production controller");
        for (const auto& cap : p.caps) if (!known(cap.player) || cap.maximum > 5) return invalid<void>("invalid political cap");
        for (const auto& modifier : p.transition_modifiers)
            if (modifier.source == 0 || modifier.multiplier.raw() <= 0) return invalid<void>("invalid transition modifier");
        std::size_t live_landed{};
        // WGS-181: authored surface transports retain their individual owners.
        for (const auto& force : p.landed) {
            if (!known(force.owner) || !type(s, force.type) || force.id == 0 || !identities.insert(force.id).second
                || force.id == std::numeric_limits<EntityId>::max()
                || std::binary_search(s.absent_forces.begin(), s.absent_forces.end(), force.id))
                return invalid<void>("surface forces must be live unique identities with valid owners");
            // WGA-410: archived delete-pending entries consume no live slot.
            const auto* actors = setup.census ? &setup.census->objects : nullptr;
            const auto actual = actors ? std::find_if(actors->begin(), actors->end(),
                [&](const auto& actor) { return actor.id == force.id; }) : std::vector<CensusObject>::const_iterator{};
            if (!actors || actual == actors->end() || !actual->delete_pending) ++live_landed;
        }
        if (live_landed > s.max_ground_forces) return invalid<void>("surface live force count exceeds configured capacity");
        for (const auto& record : p.built_structures)
            if (!record.type || !known(record.owner) || record.enable_level > 5)
                return invalid<void>("invalid tactical built-object record (WGT-84)");
        std::set<std::uint32_t> markers;
        for (const auto& entry : p.ground_layout) {
            const auto owner = setup.planets[i].owner;
            const bool landed = std::any_of(p.landed.begin(), p.landed.end(), [&](const auto& row) { return row.id == entry.object && row.owner == owner; });
            const auto* site = setup.production ? find_row(setup.production->planets, p.planet, [](const auto& row) { return row.planet; }) : nullptr;
            const bool structure = site && std::any_of(site->objects.begin(), site->objects.end(), [&](const auto& row) {
                return row.id == entry.object && row.owner == owner && row.domain == ProductionDomain::ground && row.kind == ProductionKind::structure;
            });
            if (!entry.object || (!landed && !structure) || !markers.insert(entry.marker).second) return invalid<void>("invalid ground layout");
        }
        nested_count += p.built_structures.size() + p.landed.size() + p.special_control.size() + p.caps.size() + p.transition_modifiers.size() + p.ground_layout.size();
        if (!s.state.empty()) {
            const auto& state = s.state[i];
            if (state.planet != p.planet || !known(state.current_player) || (state.target_player && !known(state.target_player))
                || (state.controller && !known(state.controller)) || (state.orbital_player && !known(state.orbital_player))
                || state.target < Fixed{} || state.target > five
                || (state.initialized && state.current_player != setup.planets[i].owner))
                return invalid<void>("invalid current or target political state");
        }
    }
    if (nested_count > galactic_max_objects) return invalid<void>("political inputs exceed object budget");
    for (std::size_t i = 0; i < s.routes.size(); ++i) if (s.routes[i].route != setup.routes[i].id)
        return invalid<void>("political routes differ from galaxy");
    for (const auto& row : s.captured_types) if (!known(row.player) || row.type == 0)
        return invalid<void>("invalid captured planet type history");
    return core::Result<void>::success();
}

core::Result<PlayerId> surface_retreat_orbit_holder(const PoliticalControlSetup* const control, const PlanetId source,
    const PlayerId owner, const std::span<const Fleet> fleets, const MovementSetup* const movement,
    const std::span<const CensusObject> actors) {
    std::vector<Fleet> orbit;
    for (const auto& fleet : fleets) if (fleet.orbit == source) orbit.push_back(fleet);
    Fleet lifted; lifted.owner = owner; lifted.orbit = source; lifted.motion.orbit_entry = std::numeric_limits<std::uint64_t>::max();
    if (control) if (const auto* row = find_row(control->planets, source, [](const auto& p) { return p.planet; }))
        for (const auto& force : row->landed) if (force.owner == owner) lifted.members.push_back({force.id, force.type});
    if (!lifted.members.empty()) orbit.push_back(std::move(lifted));
    return orbital_occupation(control, source, orbit, movement, actors);
}
core::Result<PlanetId> select_retreat_destination(const std::span<const Planet> planets,
    const PoliticalControlSetup* const control, const std::span<const Fleet> fleets, const MovementSetup* const movement,
    const std::span<const CensusObject> actors, const PlanetId source, const PlayerId owner, const bool surface,
    const std::optional<PlayerId> source_orbit, const bool base_first) {
    const auto src = std::find_if(planets.begin(), planets.end(), [&](const auto& row) { return row.id == source; });
    if (src == planets.end()) {
        return core::Result<PlanetId>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "retreat source is absent"));
    }
    // WGM-63 (#7983): a base that does not exist has no owner.
    const auto owned = [&](const ControlBase& row) { return row.level && row.owner == owner; };
    const auto base = [&](const auto id) { return control && std::any_of(control->planets.begin(), control->planets.end(),
        [&](const auto& row) { return row.planet == id && (owned(row.starbase) || owned(row.ground_base)); }); };
    const auto neutral = [&](const auto player) { return control && std::any_of(control->players.begin(), control->players.end(),
        [&](const auto& row) { return row.player == player && row.neutral; }); };
    const unsigned orbit_tier = surface && base_first ? 1 : 0, base_tier = 1 - orbit_tier;
    for (unsigned tier = 0; tier < 4; ++tier) {
        std::optional<math::Vec3> nearest; PlanetId selected{};
        // WGM-212 / WGS-184: planets have increasing creation IDs; live objects are front-inserted.
        for (auto at = planets.rbegin(); at != planets.rend(); ++at) {
            const auto& planet = *at;
            // #7983: a surface retreat leaves the battle's planet out of the last tier only.
            if (planet.id == source && (!surface || tier == 3)) continue;
            if (tier == orbit_tier) {
                const auto occupant = planet.id == source && source_orbit ? core::Result<PlayerId>::success(*source_orbit)
                    : planet.id == source ? surface_retreat_orbit_holder(control, source, owner, fleets, movement, actors)
                    : orbital_occupation(control, planet.id, fleets, movement, actors);
                if (!occupant) return core::Result<PlanetId>::failure(occupant.error());
                if (occupant.value() != owner) continue;
            } else if ((tier == base_tier && !base(planet.id)) || (tier == 2 && !neutral(planet.owner))) continue;
            const auto x = math::subtract(planet.position.x, src->position.x);
            const auto y = math::subtract(planet.position.y, src->position.y);
            const auto z = math::subtract(planet.position.z, src->position.z);
            if (!x || !y || !z) {
                return core::Result<PlanetId>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "retreat destination distance overflow"));
            }
            const math::Vec3 distance{x.value(), y.value(), z.value()};
            // WGM-211: compare squared distances strictly; equal candidates retain the first hit.
            if (!nearest || math::compare_squared_lengths(distance, *nearest) < 0) { nearest = distance; selected = planet.id; }
        }
        if (selected) return core::Result<PlanetId>::success(selected);
    }
    return core::Result<PlanetId>::success(source); // WGM-99 orbital fallback
}

bool derive_production_controllers(PoliticalControlSetup& control, const ProductionSetup& production) {
    bool changed = false;
    for (std::size_t i = 0; i < control.planets.size() && i < production.planets.size(); ++i) {
        if (production.planets[i].planet != control.planets[i].planet) continue;
        std::array<PlayerId, 2> owners{};
        for (std::size_t queue = 0; queue < owners.size(); ++queue)
            if (!production.planets[i].queues[queue].empty()) owners[queue] = production.planets[i].queues[queue].front().builder;
        if (control.planets[i].production_owner != owners) { control.planets[i].production_owner = owners; changed = true; }
    }
    return changed;
}

core::Result<ControlStep> calculate_planet_control(const PoliticalControlSetup& s, const ControlPlanet& p,
    const PlanetControl& previous, const std::span<const Fleet> orbit, const MovementSetup* movement,
    const std::span<const Route> routes, const std::uint64_t frame, const std::span<const CensusObject> actors,
    const std::map<FleetId, core::Result<bool>>* cached_skip, const PlanetProduction* live_production) {
    ControlStep out; out.state = previous;
    const auto degrade = [&](std::string_view code, std::string_view message, std::string effective) {
        core::LoadNote note; note.code = code; note.object = std::to_string(p.planet);
        note.tag = "Political_Control"; note.phase = core::LoadPhase::runtime;
        note.action = core::LoadAction::runtime_degraded; note.effective_value = std::move(effective);
        note.diagnostic_code = diagnostic_codes::invalid_setup; note.message = message;
        out.degraded = true;
        out.notes.runtime(std::move(note));
    };
    const auto add = [&](Fixed a, Fixed b, std::string_view message) {
        Fixed value{};
        if (!math::try_add(a, b, value)) {
            value = Fixed::from_raw(b.raw() < 0 ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max());
            degrade("EAWR-LOAD-1114", message, std::to_string(value.raw()));
        }
        return value;
    };
    auto& state = out.state;
    PlayerId controller = p.ground_base.level ? p.ground_base.owner : 0;
    Fixed military = Fixed::from_raw(static_cast<std::int64_t>(p.ground_base.level) * Fixed::scale);
    // WGS-186 / WGM-66: political control skips deleting transports, unlike
    // the ground-occupation query, which reads the first linked entry.
    const auto first_live = std::find_if(p.landed.begin(), p.landed.end(), [&](const auto& force) {
        const auto actor = std::lower_bound(actors.begin(), actors.end(), force.id,
            [](const auto& row, auto id) { return row.id < id; });
        return actor == actors.end() || actor->id != force.id || !actor->delete_pending;
    });
    if (first_live != p.landed.end()) { military = std::max(military, one); if (!controller) controller = first_live->owner; }
    military = std::max(military, Fixed::from_raw(static_cast<std::int64_t>(p.starbase.level) * Fixed::scale));
    if (!controller && p.starbase.level) controller = p.starbase.owner;
    if (!controller) for (auto owner : p.production_owner) if (owner) { controller = owner; break; }
    PlayerId orbital = p.starbase.level ? p.starbase.owner : 0, stealth_fallback = 0;
    std::int64_t fleet_control = 0;
    PlayerId blockade_owner = 0;
    std::vector<PlayerId> ordinary_owners;
    // WGM-67 and WGM-C01/C02: caller supplies runtime orbit-list order.
    for (const auto& fleet : orbit) {
        const auto members = live_breakdown(s, fleet.members, movement);
        if (members.empty()) continue;
        const auto live_skip = cached_skip ? (cached_skip->contains(fleet.id) ? cached_skip->at(fleet.id)
            : invalid<bool>("political_live_fleet_skip_unqualified"))
            : actors.empty() ? core::Result<bool>::success(skips(s, members))
            : fleet_combat_skip(fleet, actors, movement);
        if (!live_skip) degrade("EAWR-LOAD-1112", live_skip.error().message, "bound type stealth predicate");
        const bool stealth = live_skip ? live_skip.value() : skips(s, members);
        if (!orbital) {
            if (!stealth) orbital = fleet.owner;
            else if (!stealth_fallback) stealth_fallback = fleet.owner;
        }
        if (!stealth) { if (!blockade_owner) blockade_owner = fleet.owner; ordinary_owners.push_back(fleet.owner); }
        if (!controller && !p.surface_accessible && !stealth) { controller = fleet.owner; military = std::max(military, one); }
        for (const auto& member : members) {
            ++out.member_visits;
            const auto* t = type(s, member.type);
            if (!t) { degrade("EAWR-LOAD-1112", "missing live political type at control service", "skip contribution"); continue; }
            const auto authored = t->signed_political_control.value_or(t->political_control);
            // The typed loader bounds each signed quantity to Fixed integer range;
            // the object budget keeps their sum representable.
            fleet_control += fleet.owner == controller ? authored : -authored;
        }
    }
    if (!orbital) orbital = stealth_fallback;
    fleet_control = std::clamp(fleet_control, std::int64_t{-1}, std::int64_t{1});
    if (fleet_control >= 0) military = std::max(military, Fixed::from_raw(fleet_control * Fixed::scale));
    if (!controller && !p.destroyed && p.retains_residual) { controller = previous.current_player; military = std::max(military, one); }
    // WGM-68: caps depend on military/production/residual controller before leaning.
    const auto cap_controller = controller;
    Fixed leaning = std::min(p.leaning, five);
    if (!controller && leaning.raw() > 0) controller = p.leaning_player;
    else if (controller && leaning.raw() > 0) {
        const auto* controlling = find_row(s.players, controller, [](const auto& row) { return row.player; });
        const auto* leaning_owner = find_row(s.players, p.leaning_player, [](const auto& row) { return row.player; });
        if (!controlling || !leaning_owner) {
            degrade("EAWR-LOAD-1112", "missing faction identity for planet leaning", "zero leaning"); leaning = Fixed{};
        } else if (controlling->faction != leaning_owner->faction) leaning = Fixed::from_raw(-leaning.raw());
    }
    if (!controller) for (const auto& player : s.players) if (player.neutral) { controller = player.player; break; }
    Fixed target = add(military, Fixed::from_raw(std::min(fleet_control, std::int64_t{0}) * Fixed::scale), "political category sum overflow");
    target = add(target, leaning, "political category sum overflow");
    if (live_production) {
        if (live_production->planet != p.planet) return invalid<ControlStep>("political structure planet differs from control planet");
        // WGM-70: current ground list, then current orbital list. Zero values
        // consume no category; source ownership/faction does not filter them.
        const auto special_modifiers = [&] {
            std::size_t categories{};
            for (const auto domain : {ProductionDomain::ground, ProductionDomain::space})
                for (const auto& object : live_production->objects) {
                    if (object.kind != ProductionKind::structure || object.domain != domain) continue;
                    const auto actor = std::lower_bound(actors.begin(), actors.end(), object.id,
                        [](const auto& row, auto id) { return row.id < id; });
                    const auto current_type = actor != actors.end() && actor->id == object.id
                        ? actor->current_type : object.type;
                    const auto* source = type(s, current_type);
                    if (!source) {
                        degrade("EAWR-LOAD-1112", "missing live special political type at control service", "skip contribution");
                        continue;
                    }
                    const auto value = source->signed_political_control.value_or(source->political_control);
                    if (value == 0) continue;
                    if (categories == 3) {
                        degrade("EAWR-LOAD-1116", "special political category range exhausted", "retain first three special categories");
                        return;
                    }
                    target = add(target, Fixed::from_raw(value * Fixed::scale), "special political category overflow");
                    ++categories;
                }
        };
        special_modifiers();
    } else {
        for (const auto value : p.special_control) target = add(target, value, "special political category overflow");
    }
    Fixed trade{};
    for (const auto& route : routes) {
        ++out.route_visits;
        PlanetId other = route.from == p.planet ? route.to : (route.to == p.planet ? route.from : 0);
        if (!other) continue;
        const auto* other_state = find_row(s.state, other, [](const auto& row) { return row.planet; });
        const auto* input = find_row(s.routes, route.id, [](const auto& row) { return row.route; });
        if (other_state && input && previous.current >= one && other_state->current >= one
            && allied(s, other_state->current_player, controller))
            trade = add(trade, input->political_gain, "route political gain overflow");
    }
    target = add(target, trade, "political total overflow");
    Fixed maximum = five;
    if (cap_controller) if (const auto* cap = find_row(p.caps, cap_controller, [](const auto& row) { return row.player; }))
        maximum = cap->maximum == 0 ? five : Fixed::from_raw(static_cast<std::int64_t>(cap->maximum) * Fixed::scale);
    target = std::clamp(target, cap_controller ? one : Fixed{}, maximum);
    target = std::clamp(target, Fixed{}, five);
    state.controller = cap_controller; state.orbital_player = orbital;
    state.contested = std::any_of(ordinary_owners.begin(), ordinary_owners.end(), [&](auto owner) { return !allied(s, owner, controller); });
    if (!state.initialized) {
        state.initialized = true; state.current = target; state.current_player = controller;
        state.target = target; state.target_player = controller;
    }
    const auto before = state;
    const bool degrading = controller != state.current_player || target < state.current;
    if (state.target_player != controller || state.target != target) {
        // CGS-17: only a changed, nondegrading target edits this retained source.
        if (!degrading) {
            const auto at = std::lower_bound(s.alignment_modifiers.begin(), s.alignment_modifiers.end(),
                std::pair{p.planet, controller},
                [](const auto& row, const auto& key) { return std::pair{row.planet, row.player} < key; });
            state.alignment_multiplier.reset();
            if (at != s.alignment_modifiers.end() && at->planet == p.planet && at->player == controller)
                state.alignment_multiplier = at->multiplier;
        }
        const auto prior_target = state.target_player;
        state.target_player = controller; state.target = target;
        // WGM-72: a changed target player resets CURRENT player and amount before protection/service.
        if (controller != prior_target) { state.current_player = controller; state.current = Fixed{}; }
    }
    std::vector<const ControlAbility*> automatic;
    if (!p.destroyed) {
        const auto first = std::lower_bound(s.ability_sources.begin(), s.ability_sources.end(), p.planet,
            [](const auto& row, auto id) { return row.planet < id; });
        for (auto it = first; it != s.ability_sources.end() && it->planet == p.planet; ++it) {
            // GPC-01: target allegiance owns appropriateness, never previous current control.
            if (it->owner != state.target_player) continue;
            const auto* profile = find_row(s.ability_types, it->type, [](const auto& row) { return row.type; });
            if (!profile || it->ability >= profile->abilities.size()) {
                degrade("EAWR-LOAD-1113", "unbound political ability source", "skip ability source"); continue;
            }
            const auto& ability = profile->abilities[it->ability];
            if (ability.enabled) automatic.push_back(&ability);
        }
    }
    const bool protected_control = std::any_of(automatic.begin(), automatic.end(), [](const auto* ability) { return ability->protection; });
    if (!degrading || !protected_control) {
        std::map<std::int32_t, Fixed> modifiers;
        // RGC-130..134: alignment shares signed category -1 with ability sources.
        if (state.alignment_multiplier) modifiers.emplace(-1, *state.alignment_multiplier);
        for (const auto& row : p.transition_modifiers) {
            // WGM-C06: a deadline remains active at equality; expiry is strict.
            if (row.expires_frame && frame > row.expires_frame) continue;
            const auto category = static_cast<std::int32_t>(row.category);
            const auto it = modifiers.find(category);
            if (it == modifiers.end()) modifiers.emplace(category, row.multiplier);
            else it->second = std::min(it->second, row.multiplier);
        }
        for (const auto* ability : automatic) if (!ability->protection) {
            const auto [it, inserted] = modifiers.emplace(static_cast<std::int32_t>(ability->category), ability->multiplier);
            if (!inserted) it->second = std::min(it->second, ability->multiplier);
        }
        Fixed multiplier = one, denominator{}, delta{};
        for (const auto& [category, value] : modifiers) {
            (void)category;
            Fixed product{};
            if (!math::try_multiply(multiplier, value, product)) {
                product = Fixed::from_raw((multiplier.raw() < 0) != (value.raw() < 0)
                    ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max());
                degrade("EAWR-LOAD-1114", "transition multiplier overflow", std::to_string(product.raw()));
            }
            multiplier = product;
        }
        // CGS-17: real planet instances enable this hard-coded aggregate floor after category combination.
        multiplier = std::max(multiplier, minimum_transition_multiplier);
        if (!math::try_multiply(s.change_seconds, multiplier, denominator)
            || !math::try_multiply(denominator, Fixed::from_raw(30 * Fixed::scale), denominator)
            || !math::try_divide(one, denominator, delta) || delta.raw() <= 0)
        {
            delta = one;
            degrade("EAWR-LOAD-1115", "invalid political transition service rate", "one level per admitted frame");
        }
        Fixed distance{}, amount{};
        if (state.current_player == state.target_player) {
            if (state.current < target) {
                if (!math::try_subtract(target, state.current, distance)
                    || !math::try_add(state.current, std::min(delta, distance), amount))
                {
                    amount = target;
                    degrade("EAWR-LOAD-1114", "political transition amount overflow", std::to_string(amount.raw()));
                }
                state.current = amount;
            } else if (state.current > target) {
                if (!math::try_subtract(state.current, target, distance)
                    || !math::try_subtract(state.current, std::min(delta, distance), amount))
                {
                    amount = target;
                    degrade("EAWR-LOAD-1114", "political transition amount overflow", std::to_string(amount.raw()));
                }
                state.current = amount;
            }
        } else {
            if (!math::try_subtract(state.current, std::min(delta, state.current), amount))
            {
                amount = Fixed{};
                degrade("EAWR-LOAD-1114", "political transition amount overflow", "0");
            }
            state.current = amount;
            if (state.current == Fixed{}) state.current_player = state.target_player;
        }
    }
    out.owner_changed = before.current_player != state.current_player;
    out.stop_production = before.current >= one && state.current < one;
    state.blockaded = blockade_owner && !allied(s, blockade_owner, state.current_player);
    return core::Result<ControlStep>::success(std::move(out));
}

// WGM-53/60/188: one structure actor leaves its planet: the census row, the owner's counts and population, and the
// original-type record. The caller erases the production row. Shared by clearing and live sabotage (WGCH-29).
void GalacticSession::Impl::release_structure_object(PlanetProduction& planet, const ProductionObject& object) {
    lose_actor(object.id);
    const auto owner = std::lower_bound(production->players.begin(), production->players.end(), object.owner,
        [](const auto& row, auto id) { return row.player < id; });
    if (owner != production->players.end() && owner->player == object.owner) {
        const auto count = std::lower_bound(owner->counts.begin(), owner->counts.end(), object.type,
            [](const auto& row, auto id) { return row.type < id; });
        if (count != owner->counts.end() && count->type == object.type && count->owned) --count->owned;
        const auto offer = find_row(planet.offers.rows(), object.type, [](const auto& row) { return row.type; });
        if (offer) owner->population_used = std::max(Fixed{}, math::subtract(owner->population_used, offer->population).value());
    }
    if (std::erase_if(production_originals, [&](const auto& row) { return row.id == object.id; }))
        published_production_originals.reset();
    --live_object_count;
}

void GalacticSession::Impl::clear_control_structures(const std::size_t index, const std::optional<ProductionDomain> only,
    std::vector<EntityId>* const removed_ids, const std::set<EntityId>* const keep) {
    if (!production) return;
    auto& planet = production->planets[index];
    // WGM-53/60/188: remove actual ground/orbital special actors, not just
    // political modifier values. This is an invasion/return commit, never a tick scan.
    bool removed = false;
    std::erase_if(planet.objects, [&](const auto& object) {
        if (object.kind != ProductionKind::structure || (only && object.domain != *only)) return false;
        if (keep && keep->contains(object.id)) return false; // #9990: a structure that died in the fight is a battle loss, scored by the casualty commit
        if (control && index < control->planets.size()) {
            if (std::erase_if(control->planets[index].ground_layout, [&](const auto& row) { return row.object == object.id; }))
                dirty[static_cast<std::size_t>(StateSection::control)] = true;
        }
        if (removed_ids) removed_ids->push_back(object.id);
        if (starbase_killer) tell_scoring_death(object.id, object.owner, object.type, starbase_killer); // WAR-43a
        release_structure_object(planet, object);
        removed = true;
        return true;
    });
    if (!removed) return;
    dirty[static_cast<std::size_t>(StateSection::production)] = true;
    population_stale = true;
    invalidate_observer_projection(); // also invalidates economic source gathers
    reconcile_income_source_order();
}

void GalacticSession::Impl::refresh_ground_base_level(const std::size_t index) {
    if (!production) return;
    auto& row = production->planets[index];
    // WGS-93: the same classification start placement uses (ground-domain structures), capped at 5. The base is
    // owned by the planet's target player; level 0 clears it.
    const auto count = std::count_if(row.objects.begin(), row.objects.end(), [](const auto& object) {
        return object.domain == ProductionDomain::ground && object.kind == ProductionKind::structure;
    });
    const auto level = static_cast<std::uint32_t>(std::min<std::int64_t>(count, 5));
    const ControlBase base = level ? ControlBase{row.target_owner, level} : ControlBase{};
    bool changed = row.ground_level != static_cast<std::int64_t>(level);
    row.ground_level = static_cast<std::int64_t>(level);
    if (control) {
        auto& presence = control->planets[index];
        if (presence.ground_base != base) { presence.ground_base = base; changed = true; }
        if (level) {
            // Persistent tactical-built records survive only for the base owner at or below the new level.
            changed |= std::erase_if(presence.built_structures, [&](const auto& record) {
                return record.owner != base.owner || record.enable_level > level;
            }) != 0;
        }
        if (changed) dirty[static_cast<std::size_t>(StateSection::control)] = true;
    }
    if (!changed) return;
    dirty[static_cast<std::size_t>(StateSection::production)] = true;
    invalidate_observer_projection();
}

void GalacticSession::Impl::update_production_control(const std::size_t index, const std::uint64_t tick,
    std::vector<GalacticEvent>& events, const bool stop) {
    if (!production) return;
    auto& row = production->planets[index];
    const auto& state = control->state[index]; const auto& presence = control->planets[index];
    bool changed = false;
    const auto set = [&](auto& target, const auto value) { if (target != value) { target = value; changed = true; } };
    set(row.target_owner, state.target_player);
    // WGEP-20: admission reads the current and target PLAYERS, never the amount, so a captured planet builds at
    // once while its control is still climbing from 0. Only the WGM-74 crossing below 1 stops the queues.
    set(row.enabled, setup.production->planets[index].enabled);
    set(row.ground_occupier, presence.ground_base.level ? presence.ground_base.owner
        : (presence.landed.empty() ? PlayerId{0} : presence.landed.front().owner));
    set(row.orbit_occupier, state.orbital_player);
    set(row.landed_transports, static_cast<std::int64_t>(presence.landed.size()));
    set(row.ground_level, static_cast<std::int64_t>(presence.ground_base.level));
    set(row.starbase_owner, presence.starbase.owner);
    set(row.space_level, static_cast<std::int64_t>(presence.starbase.level));
    if (!presence.starbase.level && row.starbase_type) { retire_starbase_type(index); changed = true; }
    if (stop) {
        // WGM-74 / WGEP-56: forward cancellation of both queues, no direct refund.
        for (auto& queue : row.queues) {
            for (const auto& entry : queue) {
                events.push_back({tick, GalacticEventKind::production_cancelled, {}, row.planet,
                    entry.build_id, entry.type, GalacticRejectReason::none});
                if (native_production_outcome_handler) native_production_outcome_handler({entry.builder, entry.build_id, 0, false});
                tell_scoring_production(ScoringNotice::Kind::production_cancelled, row.planet, entry.type);
            }
            if (!queue.empty()) changed = true;
            queue.clear();
        }
        active_producers.erase(index);
    }
    if (changed) dirty[static_cast<std::size_t>(StateSection::production)] = true;
}

const std::map<PlanetId, std::vector<Route>>& GalacticSession::Impl::incident_route_rows() const {
    const auto build = [&] {
        std::map<PlanetId, std::vector<Route>> rows;
        for (const auto& route : sorted_routes()) { rows[route.from].push_back(route); rows[route.to].push_back(route); }
        return rows;
    };
    if (!incident_route_cache) incident_route_cache = std::make_shared<const std::map<PlanetId, std::vector<Route>>>(build());
    else if (verify_cached_hash && *incident_route_cache != build())
        throw std::runtime_error("galactic incident routes differ from the live route table");
    return *incident_route_cache;
}

void GalacticSession::Impl::record_capture(const ControlPlanet& p, PoliticalControlEffect& effect) {
    const auto* player = find_row(control->players, effect.new_owner, [](const auto& row) { return row.player; });
    if (p.destroyed || !player || !player->playable) return;
    const auto key = std::pair{effect.new_owner, p.type};
    auto& history = control->captured_types;
    const auto captured = std::lower_bound(history.begin(), history.end(), key,
        [](const auto& row, const auto k) { return std::pair{row.player, row.type} < k; });
    if (captured != history.end() && std::pair{captured->player, captured->type} == key) return;
    // WGM-76: record before reward delivery, including a zero or capped award.
    history.insert(captured, {effect.new_owner, p.type});
    effect.first_capture = true;
    effect.capture_reward = p.capture_reward;
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
}

void GalacticSession::record_story_capture(PoliticalControlEffect& effect) {
    if (!effect.owner_changed || !impl_->control || !impl_->economy
        || !find_row(impl_->economy->players, effect.new_owner, [](const auto& row) { return row.player; })) return;
    const auto* site = find_row(impl_->control->planets, effect.planet, [](const auto& row) { return row.planet; });
    if (site) impl_->record_capture(*site, effect);
    if (effect.first_capture) impl_->refresh_snapshot();
}

core::Result<void> GalacticSession::Impl::service_control(const PartitionExecutor& executor,
    const std::uint64_t tick, std::vector<GalacticEvent>& events, GalacticTick::Work& work) {
    if (!control) return core::Result<void>::success();
    // WGM-66: the production controller follows the live queues every tick; it is never seeded from the planet's owner.
    if (production && derive_production_controllers(*control, *production)) dirty[static_cast<std::size_t>(StateSection::control)] = true;
    // GFS-07 / GFC-06/07: admitted planet service expires visibility before
    // political progression. WGUI-23 retains a source at exact equality.
    if (observer) {
        std::vector<std::uint8_t> expired(observer->records.size());
        const auto expiry = executor.execute_phase("galactic-planet-intelligence-expiry", tick_partition_count,
            [&](std::size_t partition) {
                const auto range = partition_range(partition, expired.size());
                for (auto i = range.begin; i < range.end; ++i)
                    expired[i] = static_cast<std::uint8_t>(std::any_of(observer->records[i].sources.begin(),
                        observer->records[i].sources.end(), [&](const auto& source) {
                            return source.final_frame < clock.galactic_frame;
                        }));
            });
        if (!expiry) return core::Result<void>::failure(expiry.error());
        if (std::any_of(expired.begin(), expired.end(), [](auto value) { return value != 0; })) {
            const auto table = observer_detail::presence(*observer, sorted_fleets(), movement_inputs.get(), actor_inputs());
            // Partitioned detection, canonical ordered commit; refresh rebuilds
            // the mask from remaining independent sources, never clears them all.
            for (std::size_t i = 0; i < expired.size(); ++i) if (expired[i])
                observer_detail::refresh(observer->records[i], observer->players[i / observer->planets.size()],
                    observer->planets[i % observer->planets.size()], table, clock.galactic_frame, false);
            dirty[static_cast<std::size_t>(StateSection::observer)] = true;
            invalidate_observer_projection(false);
        }
    }
    // Same-frame control/trade inputs: the partitioned phase below only reads them and every write happens in the
    // ordered commit after it, which reads the live setup again, so no per-tick copy is needed.
    const auto& inputs = *control;
    const auto& incident_routes = incident_route_rows(); // routes never change after construction or restore
    auto fleet_rows = sorted_fleets();
    std::vector<std::optional<core::Result<ControlStep>>> staged(inputs.planets.size());
    const auto actors = actor_inputs(); // immutable publication, rebuilt only on writes
    // GFS-07 services control every eligible frame. Recursive actor ability
    // reads belong to a dirty input phase, not each planet service invocation.
    if (!actors.empty() && control_stealth_generation != observer_input_generation) {
        std::vector<std::optional<core::Result<bool>>> skip_rows(fleet_rows.size());
        const auto prepared = executor.execute_phase("galactic-control-stealth-inputs", tick_partition_count,
            [&](std::size_t partition) {
                const auto range = partition_range(partition, fleet_rows.size());
                for (auto i = range.begin; i < range.end; ++i)
                    skip_rows[i] = fleet_combat_skip(fleet_rows[i], actors, movement_inputs.get());
            });
        if (!prepared) return core::Result<void>::failure(prepared.error());
        control_stealth_inputs.clear();
        for (std::size_t i = 0; i < fleet_rows.size(); ++i)
            control_stealth_inputs.emplace(fleet_rows[i].id, std::move(*skip_rows[i]));
        control_stealth_generation = observer_input_generation;
        work.control_stealth_fleets += fleet_rows.size();
    }
    // Orbit lists take over the fleet rows once the stealth inputs above have read them.
    std::map<PlanetId, std::vector<Fleet>> orbit;
    for (auto& fleet : fleet_rows) if (fleet.orbit) orbit[fleet.orbit].push_back(std::move(fleet));
    for (auto& [id, rows] : orbit) {
        (void)id;
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.motion.orbit_entry < b.motion.orbit_entry; });
    }
    const auto* cached_skip = actors.empty() ? nullptr : &std::as_const(control_stealth_inputs);
    const auto phase = executor.execute_phase("galactic-control", tick_partition_count, [&](std::size_t partition) {
        const auto range = partition_range(partition, inputs.planets.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto it = std::as_const(orbit).find(inputs.planets[i].planet);
            const std::span<const Fleet> presence = it == orbit.end() ? std::span<const Fleet>{} : it->second;
            const auto links = std::as_const(incident_routes).find(inputs.planets[i].planet);
            const std::span<const Route> routes = links == incident_routes.end() ? std::span<const Route>{} : links->second;
            staged[i] = calculate_planet_control(inputs, inputs.planets[i], inputs.state[i], presence,
                movement_inputs ? movement_inputs.get() : nullptr, routes, clock.galactic_frame, actors, cached_skip,
                production ? &production->planets[i] : nullptr);
        }
    });
    if (!phase) return core::Result<void>::failure(phase.error());
    for (const auto& row : staged) if (!*row) return core::Result<void>::failure(row->error());
    for (std::size_t i = 0; i < staged.size(); ++i) {
        auto& value = staged[i]->value();
        if (value.degraded) merge_load_notes(value.notes);
        ++work.control_planets; work.control_route_visits += value.route_visits; work.control_member_visits += value.member_visits;
        const auto& before = control->state[i];
        const auto& p = control->planets[i];
        PoliticalControlEffect effect; effect.planet = p.planet;
        effect.old_owner = before.current_player; effect.new_owner = value.state.current_player;
        effect.owner_changed = value.owner_changed;
        effect.stop_production = value.stop_production;
        effect.refresh_visibility = !before.initialized || before.target_player != value.state.target_player || effect.owner_changed;
        if (before.current != value.state.current || before.current_player != value.state.current_player
            || before.blockaded != value.state.blockaded) ++income_control_generation;
        if (before != value.state) { control->state[i] = value.state; dirty[9] = true; }
        auto& planet = registry.get<session_detail::PlanetData>(planets.at(p.planet));
        if (effect.owner_changed) {
            control->planets[i].ground_layout.clear();
            dirty[static_cast<std::size_t>(StateSection::control)] = true;
            invalidate_observer_projection();
            --owned_planet_counts[planet.owner];
            ++owned_planet_counts[value.state.current_player];
            retire_starbase_type(i);
            record_planet_change(p.planet, planet.owner, value.state.current_player); // WGP-101
            tell_scoring_planet(p.planet, planet.owner, value.state.current_player);
            rebind_income_sources(p.planet, planet.owner, value.state.current_player);
            planet.owner = value.state.current_player; dirty[static_cast<std::size_t>(StateSection::planets)] = true;
            invalidate_income_inputs();
            reconcile_income_source_order();
            relocate_actor(p.planet, planet.owner, p.planet, 0);
            // GFS-08: ownership commit tests victory before cap/conquest consumers.
            const std::array kinds{VictoryKind::all_planets, VictoryKind::no_enemy_planets,
                VictoryKind::control_fraction, VictoryKind::homeworld_and_leader, VictoryKind::named_planets};
            if (auto tested = test_conditions(executor, kinds, tick, events); !tested) return tested;
            refresh_credit_caps(); // GFD-05: clamp before conquest listeners and fiscal.
            events.push_back({tick, GalacticEventKind::planet_owner_changed, {}, p.planet, 0, planet.owner, GalacticRejectReason::none});
            announce_owner_change(events.back());
            record_capture(p, effect);
        }
        sync_observer_control(i);
        if (effect.owner_changed) transfer_planet_spies(p.planet, effect.old_owner, effect.new_owner);
        update_production_control(i, tick, events, effect.stop_production);
        if (effect.owner_changed) {
            auto corrupted = capture_corruption(p.planet, effect.old_owner, effect.new_owner);
            if (!corrupted) return corrupted;
            if (auto refreshed = refresh_planet_technology_price(p.planet, true); !refreshed) return refreshed;
        }
        if (effect.owner_changed || effect.stop_production || effect.refresh_visibility) control_effects.push_back(effect);
    }
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::Impl::initialize_control() {
    if (!control || !setup.control->state.empty()) return core::Result<void>::success();
    // WGM-C04: tick-zero initialization sets current AND target without trade routes.
    // This is construction, outside the partitioned tick service.
    const auto inputs = *control;
    const auto all_fleets = sorted_fleets();
    for (std::size_t i = 0; i < inputs.planets.size(); ++i) {
        std::vector<Fleet> orbit;
        for (const auto& fleet : all_fleets) if (fleet.orbit == inputs.planets[i].planet) orbit.push_back(fleet);
        std::stable_sort(orbit.begin(), orbit.end(), [](const auto& a, const auto& b) { return a.motion.orbit_entry < b.motion.orbit_entry; });
        auto calculated = calculate_planet_control(inputs, inputs.planets[i], inputs.state[i], orbit,
            setup.movement ? &*setup.movement : nullptr, {}, 0, actor_inputs(), nullptr,
            production ? &production->planets[i] : nullptr);
        if (!calculated) return core::Result<void>::failure(calculated.error());
        if (calculated.value().degraded) merge_load_notes(calculated.value().notes);
        control->state[i] = calculated.value().state;
        auto& planet = registry.get<session_detail::PlanetData>(planets.at(inputs.planets[i].planet));
        if (planet.owner != calculated.value().state.current_player) control->planets[i].ground_layout.clear();
        planet.owner = calculated.value().state.current_player;
        relocate_actor(inputs.planets[i].planet, calculated.value().state.current_player, inputs.planets[i].planet, 0);
    }
    return core::Result<void>::success();
}

bool GalacticSession::Impl::human_invasion_refused(const Seat* issuer, const PlanetId planet) const {
    if (!issuer || !issuer->active || issuer->kind != SeatKind::human || !planet_access) return false;
    const auto* row = find_row(planet_access->planets, planet, [](const auto& access) { return access.planet; });
    const auto target = planets.find(planet);
    if (!row || !row->invasion_disabled || target == planets.end()) return false;
    const auto owner = registry.get<session_detail::PlanetData>(target->second).owner;
    return owner != issuer->player && !(control && allied(*control, issuer->player, owner));
}
GalacticRejectReason GalacticSession::Impl::validate_landing(PlayerId player, FleetId id, PlanetId planet, bool pending_local_conflict) const {
    return session_detail::validate_native_landing(*this, player, id, planet, pending_local_conflict, session_detail::PausedKind::surface_deploy);
}
void GalacticSession::Impl::execute_ground_layout(const GameCommand& command, std::uint64_t tick,
    std::vector<GalacticEvent>& events, bool pending_local_conflict) {
    const auto& order = std::get<SetGroundLayout>(command.payload);
    GalacticEvent event{tick, GalacticEventKind::command_executed, command.key.seat, order.planet,
        command.key.sequence, 0, GalacticRejectReason::none};
    const auto reject = [&](GalacticRejectReason reason) { event.kind = GalacticEventKind::command_rejected; event.reason = reason; events.push_back(event); };
    const auto* issuer = seat(command.key.seat);
    if (!issuer || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
    if (!control || !setup.fleet_control) return reject(GalacticRejectReason::unknown_subject);
    if (session_detail::owner_paused_refusal(*this, session_detail::PausedKind::fleet_management,
        pending_local_conflict, issuer->kind == SeatKind::human)) return reject(GalacticRejectReason::paused);
    const auto target = planets.find(order.planet);
    const auto* surface = find_row(control->planets, order.planet, [](const auto& row) { return row.planet; });
    if (target == planets.end() || !surface) return reject(GalacticRejectReason::unknown_subject);
    const auto owner = registry.get<session_detail::PlanetData>(target->second).owner;
    if (owner != issuer->player) return reject(GalacticRejectReason::not_authorized);
    if (order.entries.empty() || order.entries.size() > galactic_max_objects) return reject(GalacticRejectReason::invalid_membership);
    auto layout = surface->ground_layout;
    std::set<EntityId> seen;
    for (const auto& entry : order.entries) {
        if (!entry.object || !seen.insert(entry.object).second) return reject(GalacticRejectReason::invalid_membership);
        const bool landed = std::any_of(surface->landed.begin(), surface->landed.end(), [&](const auto& row) { return row.id == entry.object && row.owner == owner; });
        const auto* site = production ? find_row(production->planets, order.planet, [](const auto& row) { return row.planet; }) : nullptr;
        const bool structure = site && std::any_of(site->objects.begin(), site->objects.end(), [&](const auto& row) {
            return row.id == entry.object && row.owner == owner && row.domain == ProductionDomain::ground && row.kind == ProductionKind::structure;
        });
        if (!landed && !structure) return reject(GalacticRejectReason::invalid_membership);
        std::erase_if(layout, [&](const auto& row) { return row.object == entry.object; });
    }
    for (const auto& entry : order.entries) if (entry.marker) layout.push_back({entry.object, *entry.marker});
    std::set<std::uint32_t> markers;
    for (const auto& row : layout) if (!markers.insert(row.marker).second) return reject(GalacticRejectReason::invalid_membership);
    std::sort(layout.begin(), layout.end(), [](const auto& a, const auto& b) { return a.object < b.object; });
    control->planets[static_cast<std::size_t>(surface - control->planets.data())].ground_layout = std::move(layout);
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
    invalidate_observer_projection();
    events.push_back(event);
}
GalacticRejectReason GalacticSession::Impl::admit_selected_landing(PlayerId player, PlanetId planet,
    std::span<const EntityId> units, bool pending_local_conflict, std::vector<SelectedLandingMember>& result) const {
    if (!control || !setup.fleet_control) return GalacticRejectReason::unknown_subject;
    const auto* surface = find_row(control->planets, planet, [](const auto& row) { return row.planet; });
    if (!surface) return GalacticRejectReason::unknown_value;
    if (units.empty()) return GalacticRejectReason::invalid_membership;
    // WGM-39/42, GGS-10: on a defended non-allied surface the named units invade. No surface capacity applies
    // (as for the whole-fleet invasion), and each must be ground-capable against the ground holder.
    const bool invasion = surface_defended_against(*control, player, planet, movement_inputs.get());
    const auto available = invasion ? units.size() : control->max_ground_forces - surface->landed.size();
    if (units.size() > available) return GalacticRejectReason::resource_limit;
    std::set<EntityId> seen;
    std::vector<SelectedLandingMember> selected;
    std::vector<FleetMember> members;
    for (const auto id : units) {
        if (!id || !seen.insert(id).second) return GalacticRejectReason::invalid_membership;
        bool found = false;
        for (const auto& [fleet_id, entity] : fleets) {
            const auto& fleet = registry.get<session_detail::FleetData>(entity);
            const auto member = std::find_if(fleet.members.begin(), fleet.members.end(), [id](const auto& row) { return row.id == id; });
            if (member == fleet.members.end()) continue;
            if (found) return GalacticRejectReason::invalid_membership;
            if (const auto reason = validate_landing(player, fleet_id, planet, pending_local_conflict); reason != GalacticRejectReason::none) return reason;
            selected.push_back({fleet_id, *member}); members.push_back(*member); found = true;
        }
        if (!found) return GalacticRejectReason::invalid_membership;
    }
    std::vector<FleetMember> qualified;
    const auto planet_owner = invasion ? PlayerId{}
        : registry.get<session_detail::PlanetData>(planets.at(planet)).owner;
    if (const auto reason = select_landing_members(*control, *setup.fleet_control,
        movement_inputs ? movement_inputs.get() : nullptr, player, planet_owner, members, available, true, qualified);
        reason != GalacticRejectReason::none) return reason;
    result = std::move(selected);
    return GalacticRejectReason::none;
}
core::Result<bool> GalacticSession::Impl::story_landing(const PlayerId owner, const FleetId fleet, const PlanetId planet,
    std::span<const FleetMember> members, const std::span<const EntityId> ordered) {
    if (!landing_story_handler) return core::Result<bool>::success(false);
    LandingStoryNotice notice;
    notice.owner = owner; notice.fleet = fleet; notice.planet = planet; notice.direct_members = members.size();
    std::map<EntityId, std::vector<EntityId>> children;
    for (const auto& [id, actor] : actor_records) if (actor.container != id) children[actor.container].push_back(id);
    const auto original = [&](const EntityId id, const TypeId fallback) {
        const auto row = actor_records.find(id);
        return row != actor_records.end() && row->second.original_type ? row->second.original_type : fallback;
    };
    std::vector<FleetMember> to_visit(members.rbegin(), members.rend());
    std::set<EntityId> seen;
    while (!to_visit.empty()) {
        const auto member = to_visit.back(); to_visit.pop_back();
        if (!seen.insert(member.id).second) continue;
        const auto* trait = setup.fleet_control ? find_row(setup.fleet_control->types, member.type, [](const auto& row) { return row.type; }) : nullptr;
        if (trait && trait->transport) {
            if (!ordered.empty() && std::find(ordered.begin(), ordered.end(), member.id) == ordered.end()) continue;
            LandingStoryNotice::Transport transport{member.id, original(member.id, member.type), {}};
            if (const auto found = children.find(member.id); found != children.end())
                for (const auto child : found->second) transport.carried.push_back(original(child, 0));
            std::erase(transport.carried, TypeId{});
            notice.transports.push_back(std::move(transport));
        } else if (movement_inputs) {
            const auto* contents = find_row(movement_inputs->contents, member.id, [](const auto& row) { return row.container; });
            if (contents) to_visit.insert(to_visit.end(), contents->children.rbegin(), contents->children.rend());
        }
    }
    bool cyclic{};
    notice.fleet_types = session_detail::contained_types(members, children, actor_records, fleet, cyclic);
    if (notice.transports.empty()) return core::Result<bool>::success(false);
    return landing_story_handler(notice);
}
std::optional<EntityId> GalacticSession::story_invasion_transport(const PlayerId player, const PlanetId planet,
    const TypeId company) const {
    const auto& impl = *impl_;
    if (!impl.control || !impl.setup.fleet_control || !impl.planets.contains(planet)) return std::nullopt;
    const auto friendly = [&](const PlayerId other) { return other == player || allied(*impl.control, player, other); };
    if (friendly(impl.registry.get<session_detail::PlanetData>(impl.planets.at(planet)).owner)) return std::nullopt;
    std::vector<Fleet> orbit;
    for (auto& fleet : impl.sorted_fleets()) if (fleet.orbit == planet && !fleet.motion.transit) orbit.push_back(std::move(fleet));
    std::stable_sort(orbit.begin(), orbit.end(), [](const auto& a, const auto& b) { return a.motion.orbit_entry < b.motion.orbit_entry; });
    for (const auto& fleet : orbit) {
        if (!friendly(fleet.owner)) continue;
        for (const auto& member : fleet.members) {
            const auto* trait = find_row(impl.setup.fleet_control->types, member.type, [](const auto& row) { return row.type; });
            if (!trait || !trait->transport) continue;
            const auto record = impl.actor_records.find(member.id);
            if (record != impl.actor_records.end() && (record->second.dead || record->second.delete_pending)) continue;
            const auto represented = record != impl.actor_records.end() && record->second.original_type ? record->second.original_type : member.type;
            if (company && represented != company) continue;
            const auto capable = has_ground_capability(*impl.control, member, impl.movement_inputs ? impl.movement_inputs.get() : nullptr);
            if (capable && capable.value()) return member.id;
        }
    }
    return std::nullopt;
}
core::Result<bool> GalacticSession::queue_story_invasion(const PlayerId player, const PlanetId planet,
    const std::span<const EntityId> transports, std::optional<bool>* const taken_over) {
    auto& impl = *impl_;
    if (native_shadow()) return invalid<bool>("a story invasion cannot run inside the native action phase");
    if (!impl.control || !impl.setup.fleet_control || transports.empty()) return core::Result<bool>::success(false);
    const auto at = std::find_if(impl.fleets.begin(), impl.fleets.end(), [&](const auto& entry) {
        const auto& members = impl.registry.get<session_detail::FleetData>(entry.second).members;
        return std::any_of(members.begin(), members.end(), [&](const auto& row) { return row.id == transports.front(); });
    });
    if (at == impl.fleets.end()) return core::Result<bool>::success(false);
    const auto id = at->first;
    const auto& fleet = impl.registry.get<session_detail::FleetData>(at->second);
    const auto owner = fleet.owner;
    if (fleet.orbit != planet || fleet.motion.transit) return core::Result<bool>::success(false);
    const std::vector<FleetMember> members(fleet.members.begin(), fleet.members.end());
    const auto taken = impl.story_landing(owner, id, planet, members, transports);
    if (!taken) { impl.failed = true; return taken; }
    const bool refused = taken_over ? taken_over->value_or(taken.value()) : taken.value();
    if (taken_over) *taken_over = refused;
    if (refused || owner != player) return core::Result<bool>::success(false);
    const auto admitted = session_detail::admit_native_invasion_rows(impl, player, id, transports, false);
    if (!admitted) return core::Result<bool>::failure(admitted.error());
    const auto& receipt = admitted.value();
    if (!receipt.admitted) return core::Result<bool>::success(false);
    // No script reads the receipt; the queue keeps a pending request until it is served.
    impl.native_invasions.at(receipt.request).reader_released = true;
    if (!receipt.queued) impl.native_invasions.erase(receipt.request);
    return core::Result<bool>::success(receipt.queued);
}
void GalacticSession::Impl::execute_land_units(const GameCommand& command, const std::uint64_t tick,
    std::vector<GalacticEvent>& events, const bool pending_local_conflict) {
    const auto& order = std::get<LandUnits>(command.payload);
    GalacticEvent event{tick, GalacticEventKind::command_executed, command.key.seat, order.planet,
        command.key.sequence, 0, GalacticRejectReason::none};
    const auto reject = [&](GalacticRejectReason reason) { event.kind = GalacticEventKind::command_rejected; event.reason = reason; events.push_back(event); };
    const auto* issuer = seat(command.key.seat);
    if (!issuer || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
    std::vector<SelectedLandingMember> selected;
    if (const auto reason = admit_selected_landing(issuer->player, order.planet, order.units, pending_local_conflict, selected);
        reason != GalacticRejectReason::none) return reject(reason);
    if (surface_defended_against(*control, issuer->player, order.planet, movement_inputs.get())) {
        // WGM-39/42, GGS-10: retail removes each dragged transport from its fleet and lands it; on a defended
        // non-allied surface that landing starts the invasion. The named units leave their fleets together as one
        // new orbit fleet (the ordinary member transfer), whose whole-fleet landing requests the conflict for
        // them alone. Every other member stays in orbit in its own fleet.
        if (!conflict_requests_enabled) return reject(GalacticRejectReason::movement_blocked);
        if (std::all_of(selected.begin(), selected.end(), [&](const auto& row) {
                return std::binary_search(control->absent_forces.begin(), control->absent_forces.end(), row.member.id);
            })) return reject(GalacticRejectReason::invalid_membership);
        std::vector<FleetMemberRef> refs;
        for (const auto& row : selected) refs.push_back({row.fleet, row.member.id});
        const auto slot = registry.get<session_detail::FleetData>(fleets.at(selected.front().fleet)).orbit_slot;
        std::vector<GalacticEvent> transfer;
        execute_fleet({command.key, TransferFleetMembers{std::move(refs), 0, slot}}, tick, transfer, pending_local_conflict,
            false, session_detail::PausedKind::surface_deploy);
        const auto refused = std::find_if(transfer.begin(), transfer.end(),
            [](const auto& row) { return row.kind == GalacticEventKind::command_rejected; });
        if (refused != transfer.end()) return reject(refused->reason);
        FleetId invading{};
        for (const auto& row : transfer) {
            if (row.kind == GalacticEventKind::command_executed) invading = row.subject;
            else events.push_back(row);
        }
        execute_landing({command.key, LandFleet{invading, order.planet}}, tick, events, pending_local_conflict);
        return;
    }
    {
        // WST-118: the story hears the landing first and may take it over; then the units stay in orbit.
        std::vector<FleetMember> landing;
        for (const auto& row : selected) landing.push_back(row.member);
        const auto taken = story_landing(issuer->player, selected.front().fleet, order.planet, landing);
        if (!taken) return stop(taken.error());
        if (taken.value()) { events.push_back(event); return; }
    }
    const auto* supplied = find_row(control->planets, order.planet, [](const auto& row) { return row.planet; });
    const auto index = static_cast<std::size_t>(supplied - control->planets.data());
    auto& planet = control->planets[index];
    const auto& current = registry.get<session_detail::PlanetData>(planets.at(order.planet));
    if (!allied(*control, issuer->player, current.owner)) {
        if (planet.starbase.level && !allied(*control, issuer->player, planet.starbase.owner)) planet.starbase = {};
        planet.special_control.clear(); planet.production_owner = {};
        fix_built_structures(planet.built_structures, issuer->player);
        const bool had_ground_special = production && std::any_of(production->planets[index].objects.begin(),
            production->planets[index].objects.end(), [](const auto& object) {
                return object.domain == ProductionDomain::ground && object.kind == ProductionKind::structure;
            });
        clear_control_structures(index);
        if (had_ground_special) refresh_ground_base_level(index);
        PoliticalControlEffect effect; effect.planet = order.planet; effect.stop_production = true;
        effect.old_owner = current.owner; effect.new_owner = current.owner; control_effects.push_back(effect);
    }
    events.push_back(event);
    for (const auto& row : selected) {
        const auto found = fleets.find(row.fleet);
        auto& fleet = registry.get<session_detail::FleetData>(found->second);
        std::erase(fleet.members, row.member);
        planet.landed.push_back({row.member.id, row.member.type, fleet.owner});
        relocate_actor(row.member.id, fleet.owner, order.planet, order.planet);
        events.push_back({tick, GalacticEventKind::member_detached, command.key.seat, row.member.id, command.key.sequence, row.fleet, GalacticRejectReason::none});
        if (fleet.members.empty()) {
            registry.destroy(found->second); fleets.erase(found); --live_object_count;
            lose_actor(row.fleet);
            events.push_back({tick, GalacticEventKind::fleet_destroyed, command.key.seat, row.fleet, command.key.sequence, 0, GalacticRejectReason::none});
        }
    }
    publish_surface_arrivals(order.planet, std::span<const SurfaceForce>(planet.landed).last(selected.size()));
    dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
    invalidate_observer_projection();
    reconcile_income_source_order();
    dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
    if (setup.movement) dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    dirty[static_cast<std::size_t>(StateSection::control)] = true;
    population_stale = true;
}
void GalacticSession::Impl::execute_landing(const GameCommand& command, const std::uint64_t tick,
    std::vector<GalacticEvent>& events, const bool pending_local_conflict) {
    const auto& order = std::get<LandFleet>(command.payload);
    GalacticEvent event{tick, GalacticEventKind::command_executed, command.key.seat, order.fleet,
        command.key.sequence, order.planet, GalacticRejectReason::none};
    const auto reject = [&](GalacticRejectReason reason) { event.kind = GalacticEventKind::command_rejected; event.reason = reason; events.push_back(event); };
    const auto* issuer = seat(command.key.seat);
    if (!issuer || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
    if (const auto reason = validate_landing(issuer->player, order.fleet, order.planet, pending_local_conflict); reason != GalacticRejectReason::none) return reject(reason);
    const auto found = fleets.find(order.fleet);
    auto& fleet = registry.get<session_detail::FleetData>(found->second);
    {
        // WST-118: the story hears the landing first and may take it over; then the fleet stays in orbit.
        const auto taken = story_landing(fleet.owner, order.fleet, order.planet, fleet.members);
        if (!taken) return stop(taken.error());
        if (taken.value()) { events.push_back(event); return; }
    }
    const auto* supplied = find_row(control->planets, order.planet, [](const auto& row) { return row.planet; });
    // WGM-39/42/53: only the sourced empty-surface uncontested branch is owned here.
    // Defended and special hero invasions need the conflict-admission service.
    if (surface_defended_against(*control, fleet.owner, order.planet, movement_inputs.get())) {
        if (!conflict_requests_enabled) return reject(GalacticRejectReason::movement_blocked);
        // WGM-39/42: retain a transport as a live object; its qualified ground predicate
        // belongs to the payload owner. Flatten fleet containers, never substitute a
        // passenger's type for the transport's invasion identity (WGM-49).
        std::vector<FleetMember> invasion_members(fleet.members.rbegin(), fleet.members.rend());
        bool capable = false;
        while (!invasion_members.empty() && !capable) {
            const auto member = invasion_members.back(); invasion_members.pop_back();
            const auto* trait = find_row(setup.fleet_control->types, member.type, [](const auto& row) { return row.type; });
            const auto* input = type(*control, member.type);
            if (trait && trait->transport) {
                auto qualified = has_ground_capability(*control, member, movement_inputs ? movement_inputs.get() : nullptr);
                if (!qualified) return reject(GalacticRejectReason::unknown_value);
                capable = input && qualified.value()
                    && !std::binary_search(control->absent_forces.begin(), control->absent_forces.end(), member.id);
            } else if (movement_inputs) {
                const auto* contents = find_row(movement_inputs->contents, member.id, [](const auto& row) { return row.container; });
                if (contents) invasion_members.insert(invasion_members.end(), contents->children.rbegin(), contents->children.rend());
            }
        }
        if (!capable) return reject(GalacticRejectReason::invalid_membership);
        events.push_back(event);
        event.kind = GalacticEventKind::land_conflict_requested; events.push_back(event);
        return;
    }
    // WGS-187: surface linking retains existing owners and appends the arriving owner.
    const auto& current = registry.get<session_detail::PlanetData>(planets.at(order.planet));
    const bool hostile = !allied(*control, fleet.owner, current.owner);
    std::vector<FleetMember> landing;
    const auto available = control->max_ground_forces - supplied->landed.size();
    // GGS-11 / WGM-39: allied landing is independent of a passenger's tactical combat capability.
    if (const auto reason = select_landing_members(*control, *setup.fleet_control,
        movement_inputs ? movement_inputs.get() : nullptr, fleet.owner, current.owner, fleet.members, available, false, landing);
        reason != GalacticRejectReason::none) return reject(reason);
    events.push_back(event);
    auto& planet = control->planets[static_cast<std::size_t>(supplied - control->planets.data())];
    if (hostile) {
        // WGM-53: clear hostile orbital base and specials before successful uncontested landing.
        if (planet.starbase.level && !allied(*control, fleet.owner, planet.starbase.owner)) planet.starbase = {};
        planet.special_control.clear(); planet.production_owner = {};
        fix_built_structures(planet.built_structures, fleet.owner);
        const auto planet_index = static_cast<std::size_t>(supplied - control->planets.data());
        const bool had_ground_special = production && std::any_of(production->planets[planet_index].objects.begin(),
            production->planets[planet_index].objects.end(), [](const auto& object) {
                return object.domain == ProductionDomain::ground && object.kind == ProductionKind::structure;
            });
        clear_control_structures(planet_index);
        if (had_ground_special) refresh_ground_base_level(planet_index); // WGM-188: clearing the ground specials refreshes the level
        PoliticalControlEffect effect; effect.planet = order.planet; effect.stop_production = true;
        effect.old_owner = current.owner; effect.new_owner = current.owner; control_effects.push_back(effect);
    }
    for (const auto& member : landing) {
        const auto it = std::find(fleet.members.begin(), fleet.members.end(), member);
        fleet.members.erase(it); planet.landed.push_back({member.id, member.type, fleet.owner});
        relocate_actor(member.id, fleet.owner, order.planet, order.planet);
        events.push_back({tick, GalacticEventKind::member_detached, command.key.seat, member.id, command.key.sequence, order.fleet, GalacticRejectReason::none});
    }
    // WGEP-41 / WGUI-41/103: LandFleet creates the same live surface links as a placement commit;
    // reuse the one ordered observer writer (appended in member order) rather than a second path.
    publish_surface_arrivals(order.planet, std::span<const SurfaceForce>(planet.landed).last(landing.size()));
    if (fleet.members.empty()) {
        registry.destroy(found->second); fleets.erase(found); --live_object_count;
        lose_actor(order.fleet);
        events.push_back({tick, GalacticEventKind::fleet_destroyed, command.key.seat, order.fleet, command.key.sequence, 0, GalacticRejectReason::none});
    }
    dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
    invalidate_observer_projection();
    reconcile_income_source_order();
    dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
    if (setup.movement) dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    dirty[9] = true;
    population_stale = true;
}
void GalacticSession::set_control_effects_handler(ControlEffectsHandler handler) { impl_->control_handler.ordinary = std::move(handler); }

namespace {
std::vector<std::uint8_t> invasion_words(std::initializer_list<std::uint64_t> words) {
    std::vector<std::uint8_t> bytes;
    for (const auto value : words) detail::put_u64(bytes, value);
    return bytes;
}
std::optional<std::vector<std::uint64_t>> invasion_words(std::span<const std::uint8_t> bytes) {
    if (bytes.size() % 8 || bytes.size() < 16 || bytes.size() > galactic_replay_max_payload) return {};
    std::vector<std::uint64_t> words;
    for (std::size_t at = 0; at < bytes.size(); at += 8) {
        std::uint64_t value{};
        for (unsigned i = 0; i < 8; ++i) value |= std::uint64_t(bytes[at + i]) << (i * 8);
        words.push_back(value);
    }
    if (words[0] != 1) return {};
    return words;
}
}
bool GalacticSession::native_invasion_available() const noexcept { return impl_->native_invasions_enabled; }
void GalacticSession::enable_native_invasions(bool enabled) { impl_->native_invasions_enabled = enabled; }
const GalacticSession::NativeInvasion* GalacticSession::native_invasion(std::uint64_t request) const noexcept {
    if (const auto* shadow = native_shadow()) return native_shadow_invasion(*shadow, request);
    const auto found = impl_->native_invasions.find(request);
    return found == impl_->native_invasions.end() ? nullptr : &found->second;
}
const GalacticSession::NativeInvasion* GalacticSession::pending_native_invasion() const noexcept {
    if (const auto* shadow = native_shadow()) return native_shadow_pending_invasion(*shadow);
    return impl_->native_invasion_queue.empty() ? nullptr : native_invasion(impl_->native_invasion_queue.front());
}
core::Result<GalacticSession::NativeInvasionReceipt> GalacticSession::admit_native_invasion(PlayerId player, FleetId id, bool pending_local_conflict) {
    return admit_native_invasion(player, id, {}, pending_local_conflict);
}
core::Result<GalacticSession::NativeInvasionReceipt> GalacticSession::admit_native_invasion(PlayerId player, FleetId id,
    std::span<const EntityId> retained_transports, bool pending_local_conflict) {
    using Result = core::Result<NativeInvasionReceipt>;
    auto& impl = *impl_;
    if (auto* shadow = native_shadow()) return stage_native_invasion(*shadow, player, id, retained_transports, pending_local_conflict);
    auto result = session_detail::admit_native_invasion_rows(impl, player, id, retained_transports, pending_local_conflict);
    if (!result || !result.value().admitted) return result;
    const auto& receipt = result.value();
    impl.native_invasions.at(receipt.request).origin = NativeInvasion::Origin::ai_plan;
    auto bytes = invasion_words({1, retained_transports.empty() ? 1U : 4U, player, id, pending_local_conflict,
        receipt.admitted, receipt.request, receipt.queued, static_cast<std::uint64_t>(receipt.reason)});
    for (const auto transport : retained_transports) detail::put_u64(bytes, transport);
    auto recorded = append_native_effect(NativeEffectKind::invasion, std::move(bytes));
    if (!recorded) return Result::failure(recorded.error());
    return result;
}
core::Result<GalacticSession::NativeInvasionReceipt> GalacticSession::admit_native_invasion_by_command(PlayerId player, FleetId id,
    std::span<const EntityId> retained_transports) {
    using Result = core::Result<NativeInvasionReceipt>;
    if (native_shadow()) return Result::failure(invalid<void>("an invasion command cannot run inside the native action phase").error());
    return session_detail::admit_native_invasion_rows(*impl_, player, id, retained_transports, false);
}
core::Result<void> GalacticSession::Impl::complete_undefended_invasion(NativeInvasion& request, std::vector<GalacticEvent>& events) {
    const auto* supplied = find_row(control->planets, request.planet, [](const auto& row) { return row.planet; });
    if (!supplied) return invalid<void>("queued invasion surface disappeared");
    const auto index = static_cast<std::size_t>(supplied - control->planets.data());
    // WGA-236: gather the original explicit identities that still resolve.
    std::vector<std::pair<FleetId, FleetMember>> live;
    for (const auto transport : request.transports) {
        if (std::binary_search(control->absent_forces.begin(), control->absent_forces.end(), transport.id)) continue;
        const auto landed = std::find_if(supplied->landed.begin(), supplied->landed.end(), [&](const auto& row) { return row.id == transport.id && row.owner == request.invader; });
        if (landed != supplied->landed.end()) { live.emplace_back(FleetId{}, FleetMember{landed->id, landed->type}); continue; }
        for (const auto& [fleet_id, handle] : fleets) {
            const auto& fleet = registry.get<session_detail::FleetData>(handle);
            const auto current = std::find_if(fleet.members.begin(), fleet.members.end(), [&](const auto& row) { return row.id == transport.id; });
            if (fleet.owner == request.invader && current != fleet.members.end()) {
                live.emplace_back(fleet_id, *current); break;
            }
        }
    }
    if (!live.empty()) {
        auto& surface = control->planets[index];
        // The same uncontested control cleanup as WGM-53/60, without a battle result.
        surface.ground_base = {};
        if (surface.starbase.level && !allied(*control, request.invader, surface.starbase.owner)) surface.starbase = {};
        surface.special_control.clear(); surface.production_owner = {};
        fix_built_structures(surface.built_structures, request.invader);
        clear_control_structures(index);
        std::vector<EntityId> departed;
        // WGS-188: an undefended invasion preserves the recorded defender's
        // remaining transports; battle-win cleanup uses the invader instead.
        for (const auto& row : surface.landed) if (row.owner != request.defender) departed.push_back(row.id);
        std::erase_if(surface.landed, [&](const auto& row) { return row.owner != request.defender; });
        unpublish_surface_departures(request.planet, departed);
        for (const auto& [fleet_id, transport] : live) {
            auto at = fleets.find(fleet_id); if (at == fleets.end()) continue;
            auto& fleet = registry.get<session_detail::FleetData>(at->second);
            // The existing surface link gates can refuse; completion is not a placement census.
            if (!surface.surface_accessible || surface.landed.size() >= control->max_ground_forces || fleet.orbit != request.planet || fleet.motion.transit) continue;
            const auto member = std::find(fleet.members.begin(), fleet.members.end(), transport);
            if (member == fleet.members.end()) continue;
            fleet.members.erase(member); surface.landed.push_back({transport.id, transport.type, request.invader});
            publish_surface_arrivals(request.planet, std::span<const SurfaceForce>(surface.landed).last(1));
            relocate_actor(transport.id, request.invader, request.planet, request.planet);
            events.push_back({completed_tick, GalacticEventKind::member_detached, {}, transport.id, request.request, fleet_id, GalacticRejectReason::none});
            if (fleet.members.empty()) {
                registry.destroy(at->second); fleets.erase(at); --live_object_count;
                lose_actor(fleet_id);
                events.push_back({completed_tick, GalacticEventKind::fleet_destroyed, {}, fleet_id, request.request, 0, GalacticRejectReason::none});
            }
        }
        update_production_control(index, completed_tick, events, true);
        sync_observer_control(index);
        PoliticalControlEffect effect; effect.planet = request.planet; effect.stop_production = true;
        effect.old_owner = control->state[index].current_player; effect.new_owner = effect.old_owner; control_effects.push_back(effect);
        dirty[static_cast<std::size_t>(StateSection::control)] = true;
        dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
        dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
        if (setup.movement) dirty[static_cast<std::size_t>(StateSection::movement)] = true;
        population_stale = true; invalidate_observer_projection();
    }
    request.state = NativeInvasion::State::completed; request.success = true;
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::dispatch_native_invasion(std::uint64_t number, EntityId conflict) {
    auto& impl = *impl_;
    auto* request = impl.native_invasions.contains(number) ? &impl.native_invasions.at(number) : nullptr;
    if (impl.failed || !request || request->state != NativeInvasion::State::pending || impl.native_invasion_queue.empty()
        || impl.native_invasion_queue.front() != number || (conflict && conflict >= impl.next_id)) return invalid<void>("native invasion dispatch requires its retained front queue entry and reserved conflict");
    if (conflict) { request->conflict = conflict; request->state = NativeInvasion::State::conflict; }
    else {
        // WGA-236 calls the existing resume route once when the galaxy is paused.
        if (impl.clock.pause_depth) { if (auto resumed = adjust_conflict_pause(false); !resumed) return resumed; }
        std::vector<GalacticEvent> events(impl.snapshot->events().begin(), impl.snapshot->events().end());
        const auto effects_before = impl.control_effects.size();
        if (auto completed = impl.complete_undefended_invasion(*request, events); !completed) return completed;
        if (const auto fleet = impl.fleets.find(request->fleet); fleet != impl.fleets.end()) {
            auto& row = impl.registry.get<session_detail::FleetData>(fleet->second);
            if (row.raid_destination == request->planet) {
                row.raid_destination.reset(); impl.dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
            }
        }
        impl.native_invasion_transport_count -= request->transports.size(); request->transports.clear();
        if (impl.control_handler.ordinary && impl.control_effects.size() != effects_before) {
            const auto planets = impl.sorted_planets();
            if (auto delivered = impl.control_handler.ordinary(std::span(impl.control_effects).subspan(effects_before), planets); !delivered) return delivered;
        }
        impl.native_invasion_queue.erase(impl.native_invasion_queue.begin());
        impl.snapshot = impl.make_snapshot(std::move(events));
        if (auto delivered = impl.deliver_actor_changes(); !delivered) return delivered;
        if (request->reader_released) impl.native_invasions.erase(number);
    }
    impl.dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    return append_native_effect(NativeEffectKind::invasion, invasion_words({1, 2, number, conflict}), NativeEffectPhase::world_service);
}
core::Result<void> GalacticSession::Impl::end_ai_invasion(const std::uint64_t number, const std::uint64_t tick, std::vector<GalacticEvent>& events) {
    const auto at = native_invasions.find(number);
    auto& request = at->second;
    // Only the raid's own request owns its fleet's marker; a direct order of the same fleet never touches it.
    const auto raid = request.origin == NativeInvasion::Origin::ai_raid ? request.fleet : FleetId{};
    const auto planet = request.planet;
    native_invasion_transport_count -= request.transports.size(); request.transports.clear();
    std::erase(native_invasion_queue, number);
    if (request.reader_released) native_invasions.erase(at); // nobody reads a result
    else { request.state = NativeInvasion::State::completed; request.success = false; request.conflict = 0; request.taken = false; } // the plan's release frees the row
    dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    return raid ? end_waiting_raid(raid, planet, tick, events) : core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::drop_planned_invasions(const PlayerId player, const std::uint64_t tick, std::vector<GalacticEvent>& events) {
    // The seat command that brings the human is recorded, so a replay ends the same requests at the same tick and nothing is journaled.
    const auto queued = native_invasion_queue;
    for (const auto number : queued) {
        auto& request = native_invasions.at(number);
        if (request.invader != player || request.origin == NativeInvasion::Origin::other) continue;
        if (request.state == NativeInvasion::State::conflict) { // already a battle: it goes on
            request.taken = true; dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
        } else if (auto ended = end_ai_invasion(number, tick, events); !ended) return ended;
    }
    return core::Result<void>::success();
}
core::Result<bool> GalacticSession::reopen_native_invasion(EntityId conflict) {
    auto& impl = *impl_;
    if (impl.failed) return invalid<bool>("the session has failed");
    if (!conflict || impl.native_invasion_queue.empty()) return core::Result<bool>::success(false);
    const auto found = impl.native_invasions.find(impl.native_invasion_queue.front());
    if (found == impl.native_invasions.end()) return core::Result<bool>::success(false);
    auto& request = found->second;
    if (request.state != NativeInvasion::State::conflict || request.conflict != conflict) return core::Result<bool>::success(false);
    if (request.taken) { // WGS-P10: the battle never began, and the AI that ordered the invasion has lost the faction since
        std::vector<GalacticEvent> events(impl.snapshot->events().begin(), impl.snapshot->events().end());
        if (auto ended = impl.end_ai_invasion(request.request, impl.completed_tick, events); !ended) return core::Result<bool>::failure(ended.error());
        impl.snapshot = impl.publish_native_snapshot(std::move(events));
        return core::Result<bool>::success(true);
    }
    request.state = NativeInvasion::State::pending; request.conflict = 0;
    impl.dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    return core::Result<bool>::success(true);
}
core::Result<void> GalacticSession::finish_native_invasion(EntityId conflict, PlayerId winner) {
    auto& impl = *impl_;
    if (impl.native_invasion_queue.empty()) return core::Result<void>::success();
    auto& request = impl.native_invasions.at(impl.native_invasion_queue.front());
    if (request.state != NativeInvasion::State::conflict || request.conflict != conflict) return core::Result<void>::success();
    if (winner != request.invader && winner != request.defender) return invalid<void>("native invasion completion has no matching actual winner");
    request.state = NativeInvasion::State::completed; request.success = winner == request.invader;
    if (const auto at = impl.fleets.find(request.fleet); at != impl.fleets.end()) {
        auto& fleet = impl.registry.get<session_detail::FleetData>(at->second);
        if (fleet.raid_destination == request.planet) {
            fleet.raid_destination.reset();
            impl.dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
        }
    }
    impl.native_invasion_transport_count -= request.transports.size(); request.transports.clear();
    impl.native_invasion_queue.erase(impl.native_invasion_queue.begin());
    const auto number = request.request;
    if (request.reader_released) impl.native_invasions.erase(number);
    impl.dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    impl.refresh_snapshot();
    // The trusted world outcome/child journal already records this actual winner.
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::call_off_invasion(const EntityId conflict, const PlanetId planet, const PlayerId invader,
    const std::span<const CalledOffForce> returning) {
    auto& impl = *impl_;
    if (impl.failed || native_shadow() || !conflict) return invalid<void>("calling off an invasion needs its pending conflict");
    std::vector<GalacticEvent> events(impl.snapshot->events().begin(), impl.snapshot->events().end());
    if (const auto* front = pending_native_invasion(); front && front->state == NativeInvasion::State::conflict && front->conflict == conflict) {
        const auto fleet = front->fleet;
        if (auto ended = impl.end_ai_invasion(front->request, impl.completed_tick, events); !ended) return ended;
        // A person's raid carries the same marker as the AI's; without one this does nothing.
        if (auto ended = impl.end_waiting_raid(fleet, planet, impl.completed_tick, events); !ended) return ended;
    }
    const auto emit = [&](const GalacticEventKind kind, const EntityId subject, const std::uint64_t value) {
        events.push_back({impl.completed_tick, kind, {}, subject, 0, value, GalacticRejectReason::none});
    };
    const auto in_orbit = [&](const FleetId id) -> session_detail::FleetData* {
        const auto at = impl.fleets.find(id);
        if (at == impl.fleets.end()) return nullptr;
        auto& fleet = impl.registry.get<session_detail::FleetData>(at->second);
        return fleet.owner == invader && fleet.orbit == planet && !fleet.motion.transit ? &fleet : nullptr;
    };
    std::set<FleetId> changed;
    for (const auto& row : returning) {
        auto* landing = in_orbit(row.landing);
        auto* origin = in_orbit(row.origin);
        if (!landing || !origin || landing == origin) continue;
        const auto member = std::find_if(landing->members.begin(), landing->members.end(), [&](const auto& m) { return m.id == row.member; });
        if (member == landing->members.end()) continue;
        origin->members.push_back(*member); landing->members.erase(member);
        impl.relocate_actor(row.member, invader, planet, row.origin);
        emit(GalacticEventKind::member_detached, row.member, row.landing);
        emit(GalacticEventKind::member_attached, row.member, row.origin);
        changed.insert(row.landing); changed.insert(row.origin);
    }
    for (const auto id : changed) {
        const auto at = impl.fleets.find(id);
        if (!impl.registry.get<session_detail::FleetData>(at->second).members.empty()) { impl.refresh_fleet_combat_skip(id); continue; }
        impl.lose_actor(id);
        impl.registry.destroy(at->second); impl.fleets.erase(at); --impl.live_object_count;
        emit(GalacticEventKind::fleet_destroyed, id, 0);
    }
    if (!changed.empty()) {
        impl.population_stale = true;
        impl.dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
        impl.dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
        if (impl.setup.movement) impl.dirty[static_cast<std::size_t>(StateSection::movement)] = true;
        impl.invalidate_observer_projection();
        impl.reconcile_income_source_order();
    }
    impl.snapshot = impl.publish_native_snapshot(std::move(events));
    return impl.deliver_actor_changes();
}
core::Result<void> GalacticSession::retire_native_invasion(std::uint64_t number) {
    if (auto* shadow = native_shadow()) return stage_native_retire_invasion(*shadow, number);
    auto& impl = *impl_;
    const auto found = impl.native_invasions.find(number);
    if (impl.failed || found == impl.native_invasions.end()) return invalid<void>("invasion reader release requires its retained identity");
    auto& request = found->second;
    if (request.reader_released) return core::Result<void>::success();
    request.reader_released = true;
    if (request.state == NativeInvasion::State::completed || request.state == NativeInvasion::State::unqueued) impl.native_invasions.erase(found);
    impl.dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    return append_native_effect(NativeEffectKind::invasion, invasion_words({1, 3, number}));
}
core::Result<void> GalacticSession::retire_native_invasion_by_command(std::uint64_t number) {
    if (native_shadow()) return invalid<void>("an invasion command cannot run inside the native action phase");
    auto& impl = *impl_;
    const auto found = impl.native_invasions.find(number);
    if (impl.failed || found == impl.native_invasions.end()) return invalid<void>("invasion reader release requires its retained identity");
    auto& request = found->second;
    if (request.reader_released) return core::Result<void>::success();
    request.reader_released = true;
    if (request.state == NativeInvasion::State::completed || request.state == NativeInvasion::State::unqueued) impl.native_invasions.erase(found);
    impl.dirty[static_cast<std::size_t>(StateSection::native_invasions)] = true;
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::Impl::replay_native_invasion(GalacticSession& world, const NativeEffect& effect) {
    const auto words = invasion_words(std::span<const std::uint8_t>(effect.payload));
    if (!words) return invalid<void>("native invasion effect framing is invalid");
    const auto& input = *words;
    if (effect.phase == NativeEffectPhase::barrier && ((input.size() == 9 && input[1] == 1) || (input.size() > 9 && input[1] == 4)) && input[2] && input[2] <= std::numeric_limits<PlayerId>::max()
        && input[4] <= 1 && input[5] == 1 && input[7] <= 1 && input[8] == 0) {
        auto receipt = world.admit_native_invasion(static_cast<PlayerId>(input[2]), input[3],
            std::span(input).subspan(9), input[4] != 0);
        if (!receipt) return core::Result<void>::failure(receipt.error());
        if (receipt.value() != NativeInvasionReceipt{true, input[6], input[7] != 0, static_cast<GalacticRejectReason>(input[8])}) return invalid<void>("native invasion admission differs from recorded receipt");
        return core::Result<void>::success();
    }
    if (effect.phase == NativeEffectPhase::world_service && input.size() == 4 && input[1] == 2) return world.dispatch_native_invasion(input[2], input[3]);
    if (effect.phase == NativeEffectPhase::barrier && input.size() == 3 && input[1] == 3) return world.retire_native_invasion(input[2]);
    return invalid<void>("native invasion effect does not match its recorded owner phase");
}
core::Result<void> GalacticSession::replay_native_invasion_service() {
    auto& impl = *impl_;
    if (!impl.native_replaying || impl.native_replay_cursor == impl.native_replay.size()) return core::Result<void>::success();
    const auto effect = impl.native_replay[impl.native_replay_cursor];
    if (effect.kind != NativeEffectKind::invasion || effect.phase != NativeEffectPhase::world_service || effect.frontier != impl.completed_tick) return core::Result<void>::success();
    auto consumed = consume_native_effect(NativeEffectKind::invasion); if (!consumed) return core::Result<void>::failure(consumed.error());
    struct Applying { bool& flag; explicit Applying(bool& value) : flag(value) { flag = true; } ~Applying() { flag = false; } } applying(impl.native_applying);
    return impl.replay_native_invasion(*this, effect);
}

core::Result<GalacticSession::NativeTransportLandingGate> GalacticSession::native_transport_landing_available(PlayerId player, PlanetId id,
    std::optional<std::uint32_t> live_landed) const {
    using Result = core::Result<NativeTransportLandingGate>;
    if (const auto* shadow = native_shadow()) return native_shadow_landing_available(*shadow, player, id, live_landed);
    const auto& impl = *impl_;
    if (!impl.control) return invalid<NativeTransportLandingGate>("automatic landing surface owner unavailable");
    const auto* surface = find_row(impl.control->planets, id, [](const auto& row) { return row.planet; });
    if (!surface) return invalid<NativeTransportLandingGate>("automatic landing surface identity unavailable");
    // WGA-416 / ADR-009: the world owner revalidates capacity at commit.
    // The publication's incremented count is only a checked staging hint.
    const auto actual_landed = landed_count(*surface, impl.actor_records);
    assert(!live_landed || *live_landed == actual_landed);
    (void)live_landed; // The hint has no authority in builds without assertions.
    if (actual_landed >= impl.control->max_ground_forces) return Result::success(NativeTransportLandingGate::capacity);
    if (!surface->surface_accessible) return Result::success(NativeTransportLandingGate::surface);
    // WGS-187: ownership safety belongs to the caller, not the surface link.
    // mixed_allied_owner_unavailable is a reserved diagnostic value, never emitted.
    return Result::success(NativeTransportLandingGate::admitted);
}
core::Result<GalacticSession::NativeTransportLandingReceipt> GalacticSession::land_native_transport(
    PlayerId player, EntityId actor, PlanetId id, bool pending_local_conflict, std::optional<std::uint32_t> live_landed) {
    using Result = core::Result<NativeTransportLandingReceipt>;
    auto& impl = *impl_;
    if (auto* shadow = native_shadow()) return stage_native_actor_land(*shadow, player, actor, id, pending_local_conflict, live_landed);
    std::vector<GalacticEvent> events;
    auto prepared = session_detail::land_native_transport_rows(impl, player, actor, id, pending_local_conflict, live_landed, events);
    if (!prepared) return Result::failure(prepared.error());
    const auto receipt = prepared.value().receipt;
    if (prepared.value().published) {
        const auto old = impl.snapshot->events();
        events.insert(events.begin(), old.begin(), old.end());
        impl.snapshot = impl.publish_native_snapshot(std::move(events));
    }
    if (auto saved = impl.journal_native_receipt(*this, NativeEffectKind::actor_land, player, actor, id,
        pending_local_conflict, nullptr, receipt.event); !saved) return Result::failure(saved.error());
    if (prepared.value().published) if (auto delivered = impl.deliver_actor_changes(); !delivered) return Result::failure(delivered.error());
    return Result::success(receipt);
}

core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::land_native_transports(PlayerId player, FleetId id,
    bool pending_local_conflict) {
    using Result = core::Result<NativeFleetReceipt>;
    auto& impl = *impl_;
    if (auto* shadow = native_shadow()) return stage_native_land(*shadow, player, id, pending_local_conflict);
    std::vector<GalacticEvent> events;
    auto prepared = session_detail::land_native_transports_rows(impl, player, id, pending_local_conflict, events);
    if (!prepared) return Result::failure(prepared.error());
    if (!prepared.value().published && prepared.value().receipt.admitted && impl.ability_host && impl.setup.ability_host) {
        // WGA-234: hostile surface deployment uses the transport's ability
        // callback instead of ordinary landing. Shadows only stage the landing;
        // this runs on the ordered live replay, never in a worker partition.
        const auto fleet = impl.fleets.find(id);
        if (fleet != impl.fleets.end()) {
            const auto& row = impl.registry.get<session_detail::FleetData>(fleet->second);
            const auto orbit = row.orbit;
            const auto* surface = find_row(impl.control->planets, orbit, [](const auto& value) { return value.planet; });
            const auto seat = std::find_if(impl.seats.begin(), impl.seats.end(), [player](const auto& value) {
                return value.player == player && value.active;
            });
            if (surface && surface->surface_accessible && surface->landed.size() != impl.control->max_ground_forces
                && seat != impl.seats.end()
                && !session_detail::native_allied(*impl.control, player,
                    impl.registry.get<session_detail::PlanetData>(impl.planets.at(orbit)).owner)) {
                const auto members = row.members;
                for (auto at = members.rbegin(); at != members.rend(); ++at) {
                    const auto* trait = find_row(impl.setup.fleet_control->types, at->type, [](const auto& value) { return value.type; });
                    if (trait && trait->transport) {
                        // Prepared shadow landing has no ability effects. Publish only
                        // this live callback's actor changes through the retained owner.
                        struct RestoreActorHandler {
                            Impl& owner;
                            NativeActorChangesHandler saved;
                            ~RestoreActorHandler() { owner.native_actor_changes_handler = std::move(saved); }
                        } restore{impl, impl.native_actor_changes_handler};
                        if (!impl.native_actor_changes_handler && impl.native_live_ability_actor_changes)
                            impl.native_actor_changes_handler = *impl.native_live_ability_actor_changes;
                        impl.dispatch_ground_ability(at->id, orbit, seat->seat_id, 0, impl.completed_tick, events, false);
                    }
                }
            }
        }
    }
    if (!prepared.value().published && events.empty()) return Result::success(prepared.value().receipt);
    const auto old = impl.snapshot->events();
    events.insert(events.begin(), old.begin(), old.end());
    impl.snapshot = impl.publish_native_snapshot(std::move(events));
    const NativeFleetReceipt receipt{true, id};
    if (auto journaled = impl.journal_native_receipt(*this, NativeEffectKind::land, player, id, 0,
        pending_local_conflict, nullptr, receipt); !journaled) return Result::failure(journaled.error());
    if (auto delivered = impl.deliver_actor_changes(); !delivered) return Result::failure(delivered.error());
    return Result::success(receipt);
}

core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::Impl::launch_surface_units(PlayerId player,
    std::span<const EntityId> units, FleetId target, std::uint8_t slot, bool blockade_gate, const LaunchAdmission& admit,
    bool& admission_ran) {
    return session_detail::launch_native_surface_units(*this, player, units, target, slot, blockade_gate, admit, admission_ran);
}

void GalacticSession::Impl::execute_launch(const GameCommand& command, const std::uint64_t tick,
    std::vector<GalacticEvent>& events, const bool pending_local_conflict, const bool orbit_test) {
    const auto& order = std::get<LaunchFromSurface>(command.payload);
    GalacticEvent event{tick, GalacticEventKind::command_executed, command.key.seat, order.units.front(),
        command.key.sequence, order.target, GalacticRejectReason::none};
    const auto reject = [&](GalacticRejectReason reason) {
        event.kind = GalacticEventKind::command_rejected; event.reason = reason; events.push_back(event);
    };
    const auto* issuer = seat(command.key.seat);
    if (!issuer || !issuer->active) return reject(GalacticRejectReason::inactive_seat);
    if (!control || !setup.fleet_control) return reject(GalacticRejectReason::unknown_value);
    const auto first = events.size();
    bool admission_ran{};
    const auto launched = launch_surface_units(issuer->player, order.units, order.target, order.slot, false,
        [&](const CommandPayload& payload) {
            // The ordinary fleet owner publishes this command's own executed/rejected event.
            execute_fleet(GameCommand{command.key, payload}, tick, events, pending_local_conflict, false, session_detail::PausedKind::surface_deploy);
            NativeFleetReceipt receipt;
            for (auto i = first; i < events.size(); ++i) {
                if (events[i].kind == GalacticEventKind::command_rejected) receipt.reason = events[i].reason;
                else if (events[i].kind == GalacticEventKind::command_executed) {
                    receipt.admitted = true; receipt.object = events[i].subject;
                }
            }
            return core::Result<NativeFleetReceipt>::success(receipt);
        }, admission_ran);
    if (!admission_ran) return reject(launched ? launched.value().reason : GalacticRejectReason::invalid_membership);
    // WGM-216: a new fleet enters its orbit like an arrival, so an enemy there starts the space battle. Units added
    // to an existing fleet only join it.
    if (!orbit_test || order.target || !movement_inputs) return;
    FleetId created{};
    for (auto i = first; i < events.size(); ++i)
        if (events[i].kind == GalacticEventKind::command_executed) created = events[i].subject;
    const auto fleet = fleets.find(created);
    if (fleet == fleets.end()) return;
    const auto orbit = registry.get<session_detail::FleetData>(fleet->second).orbit;
    const auto* entry = find_row(movement_inputs->access, std::pair{issuer->player, orbit},
        [](const auto& row) { return std::pair{row.player, row.planet}; });
    if (!entry || !entry->accessible || !entry->potential_conflict) return;
    if (auto checked = recheck_movement_orbit(created, tick, events, false); !checked) // its one link is told already (WST-31)
        events.push_back({tick, GalacticEventKind::movement_canceled, command.key.seat, created,
            command.key.sequence, orbit, GalacticRejectReason::unknown_value});
}

void GalacticSession::Impl::execute_launch_fleet(const GameCommand& command, const std::uint64_t tick,
    std::vector<GalacticEvent>& events, const bool pending_local_conflict, const bool land_on_arrival) {
    const auto& order = std::get<LaunchFleet>(command.payload);
    const auto* issuer = seat(command.key.seat);
    // WGM-07 deviation: a launch is launch leg plus move leg. While paused, both kinds must admit up front,
    // so a refused move leg never leaves a launched fleet that cannot depart.
    if (issuer && issuer->active && control && setup.fleet_control
        && session_detail::owner_paused_refusal(*this, session_detail::PausedKind::fleet_move, pending_local_conflict,
            issuer->kind == SeatKind::human)) {
        events.push_back({tick, GalacticEventKind::command_rejected, command.key.seat, order.units.front(),
            command.key.sequence, order.path.back(), GalacticRejectReason::paused});
        return;
    }
    PlanetId source{};
    if (issuer && issuer->active && control) {
        for (const auto& planet : control->planets) {
            const auto unit = std::find_if(planet.landed.begin(), planet.landed.end(),
                [&](const auto& row) { return row.id == order.units.front(); });
            if (unit == planet.landed.end() || unit->owner != issuer->player) continue;
            source = planet.planet;
            // A malformed source path must not turn a surface unit into an orbiting one.
            if (order.path.front() != source) {
                events.push_back({tick, GalacticEventKind::command_rejected, command.key.seat, order.units.front(),
                    command.key.sequence, order.path.back(), GalacticRejectReason::invalid_path});
                return;
            }
            break;
        }
    }
    const auto begin = events.size();
    // WGM-199: use the surface owner and resolve its generated identity here,
    // never from a predicted object counter in presentation.
    execute_launch({command.key, LaunchFromSurface{order.units, 0, 2}}, tick, events, pending_local_conflict, false);
    FleetId id{};
    for (auto i = begin; i < events.size(); ++i) {
        if (events[i].kind != GalacticEventKind::command_executed) continue;
        // Ordinary fleet admission emits exactly one executed event on success, none on refusal.
        assert(!id && "surface fleet admission emitted multiple executed events");
        id = events[i].subject;
    }
    if (!id) return;
    assert(issuer && source);
    const auto cancel = [&](GalacticRejectReason reason) {
        events.push_back({tick, GalacticEventKind::movement_canceled, command.key.seat, id,
            command.key.sequence, order.path.back(), reason});
    };
    const auto linked = events.size();
    if (auto checked = recheck_movement_orbit(id, tick, events, false); !checked) { // its one link is told already (WST-31)
        // Launch is committed. Only its travel continuation failed to obtain a movement owner.
        cancel(GalacticRejectReason::unknown_value);
        return;
    }
    // WGM-199: source-orbit conflict consumes the launch's movement continuation.
    if (std::any_of(events.begin() + static_cast<std::ptrdiff_t>(linked), events.end(),
        [](const auto& event) { return event.kind == GalacticEventKind::movement_conflict; })) return;
    // GGS-06: retain the landing request before travel admission. Ordinary travel
    // refusal retains the launched fleet and this request; entry denial re-lands it.
    if (land_on_arrival) {
        registry.get<session_detail::FleetData>(fleets.at(id)).motion.land_on_arrival = true;
        dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    }
    // An absent destination is not a qualified entry result. Keep the committed
    // launch but cancel travel for every issuer, including nonhuman owners.
    if (!planets.contains(order.path.back())) return cancel(GalacticRejectReason::unknown_value);
    const bool human = std::any_of(seats.begin(), seats.end(), [&](const auto& row) {
        return row.player == issuer->player && row.kind == SeatKind::human;
    });
    const auto* entry = human ? find_row(movement_inputs->access, std::pair{issuer->player, order.path.back()},
        [](const auto& row) { return std::pair{row.player, row.planet}; }) : nullptr;
    if (human && !entry) return cancel(GalacticRejectReason::unknown_value);
    // WGM-200: this per-player result is prequalified by the entry owner, including
    // restriction/story exceptions. It is not the planet's raw restriction flag.
    if (human && !entry->accessible) {
        std::vector<GalacticEvent> removal;
        execute_fleet({command.key, RemoveFleetMembers{id, order.units}}, tick, removal, pending_local_conflict, false, session_detail::PausedKind::surface_deploy);
        const auto refused = std::find_if(removal.begin(), removal.end(), [](const auto& event) {
            return event.kind == GalacticEventKind::command_rejected;
        });
        // The just-admitted group is wholly owned and attached to this fleet, so
        // removal cannot refuse. Keep a cancellation if that admission invariant changes.
        if (refused != removal.end()) return cancel(refused->reason);
        for (const auto& event : removal)
            if (event.kind != GalacticEventKind::command_executed) events.push_back(event);
        auto surface = std::find_if(control->planets.begin(), control->planets.end(),
            [source](const auto& row) { return row.planet == source; });
        assert(surface != control->planets.end());
        std::vector<SurfaceForce> arrivals;
        arrivals.reserve(order.units.size());
        for (const auto actor : order.units) {
            const auto& unit = detached_units.at(actor);
            arrivals.push_back({actor, unit.member.type, unit.owner});
        }
        // WGM-199: the leading unit re-lands first; followers see its surface parent
        // and append there in order. Restore links without a fresh landing/capacity gate.
        surface->landed.insert(surface->landed.end(), arrivals.begin(), arrivals.end());
        for (const auto& unit : arrivals) {
            relocate_actor(unit.id, unit.owner, source, source);
            detached_units.erase(unit.id);
        }
        publish_surface_arrivals(source, arrivals);
        dirty[static_cast<std::size_t>(StateSection::control)] = true;
        population_stale = true;
        invalidate_observer_projection();
        cancel(GalacticRejectReason::movement_blocked);
        return;
    }
    execute_movement({command.key, MoveFleet{id, order.path, order.destination_slot, false, order.destination_actor}}, tick, events, pending_local_conflict);
}

core::Result<GalacticSession::NativeFleetReceipt> GalacticSession::launch_native_transport(PlayerId player,
    EntityId id, FleetId target, bool pending_local_conflict) {
    using Result = core::Result<NativeFleetReceipt>;
    auto& impl = *impl_;
    if (impl.failed || !impl.control || !impl.setup.fleet_control)
        return invalid<NativeFleetReceipt>("native launch requires its live control owner");
    if (auto* shadow = native_shadow()) return stage_native_launch(*shadow, player, id, target, pending_local_conflict);
    const auto restore_view = [&] {
        // Rejected admission published the temporary detached row. Restore
        // the unchanged completed view as well as the authoritative table.
        impl.snapshot = impl.publish_native_snapshot(std::vector<GalacticEvent>(impl.snapshot->events().begin(), impl.snapshot->events().end()));
    };
    bool admission_ran{};
    const std::array<EntityId, 1> units{id};
    auto launched = impl.launch_surface_units(player, units, target, 0, true, [&](const CommandPayload& payload) {
        // The logical launch owns its temporary detached link; nested fleet
        // admission must not record an effect lacking that link on replay.
        const auto previous_applying = impl.native_applying;
        impl.native_applying = true; impl.launch_leg = true;
        auto accepted = admit_native_fleet(player, payload, pending_local_conflict);
        impl.native_applying = previous_applying; impl.launch_leg = false;
        return accepted;
    }, admission_ran);
    if (!launched) { if (admission_ran) restore_view(); return launched; }
    if (!admission_ran) return launched; // gate refusal: nothing published or journaled
    if (!launched.value().admitted) {
        restore_view();
        if (auto journaled = impl.journal_native_receipt(*this, NativeEffectKind::launch, player, id, target,
            pending_local_conflict, nullptr, launched.value()); !journaled) return Result::failure(journaled.error());
        return launched;
    }
    restore_view();
    if (auto journaled = impl.journal_native_receipt(*this, NativeEffectKind::launch, player, id, target,
        pending_local_conflict, nullptr, launched.value()); !journaled) return Result::failure(journaled.error());
    if (impl.hold_script_delivery) return launched;
    if (auto delivered = impl.deliver_actor_changes(); !delivered) return Result::failure(delivered.error());
    return launched;
}

core::Result<void> GalacticSession::add_tactical_built_structure(PlanetId planet,
    const TacticalBuiltStructure& record, PlayerId holder_owner) {
    auto& impl = *impl_;
    if (!impl.control) return invalid<void>("tactical persistence requires a galactic control parent");
    const auto* supplied = find_row(impl.control->planets, planet, [](const auto& p) { return p.planet; });
    if (!supplied || !record.type || record.enable_level > 5 || holder_owner != record.owner
        || !find_row(impl.control->players, record.owner, [](const auto& p) { return p.player; }))
        return invalid<void>("invalid tactical built-object writer context (WGT-84)");
    if (std::any_of(supplied->built_structures.begin(), supplied->built_structures.end(),
        [&](const auto& row) { return row.stands_at(record.position); })) return core::Result<void>::success();
    std::size_t total{};
    for (const auto& p : impl.control->planets)
        total += p.built_structures.size() + p.landed.size() + p.special_control.size() + p.caps.size() + p.transition_modifiers.size();
    if (total >= galactic_max_objects) return invalid<void>("tactical persistence exceeds object budget");
    if (auto journaled = append_native_effect(NativeEffectKind::tactical_built, built_structure_receipt(true, planet, record, holder_owner)); !journaled)
        return journaled;
    impl.control->planets[static_cast<std::size_t>(supplied - impl.control->planets.data())].built_structures.push_back(record);
    impl.dirty[9] = true;
    impl.refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::remove_tactical_built_structure(PlanetId planet, TypeId original, math::Vec3 position) {
    auto& impl = *impl_;
    if (!impl.control) return invalid<void>("tactical persistence requires a galactic control parent");
    const auto* supplied = find_row(impl.control->planets, planet, [](const auto& p) { return p.planet; });
    if (!supplied || !original) return invalid<void>("invalid tactical built-object removal context");
    auto& records = impl.control->planets[static_cast<std::size_t>(supplied - impl.control->planets.data())].built_structures;
    const auto at = std::find_if(records.begin(), records.end(), [&](const auto& r) { return r.type == original && r.stands_at(position); });
    if (at == records.end()) return core::Result<void>::success();
    if (auto journaled = append_native_effect(NativeEffectKind::tactical_built,
        built_structure_receipt(false, planet, {original, position, 0, 0}, 0)); !journaled) return journaled;
    records.erase(at);
    impl.dirty[9] = true;
    impl.refresh_snapshot();
    return core::Result<void>::success();
}
core::Result<void> GalacticSession::fix_tactical_built_structures(PlanetId planet, PlayerId winner) {
    auto& impl = *impl_;
    if (!impl.control) return core::Result<void>::success();
    const auto* supplied = find_row(impl.control->planets, planet, [](const auto& p) { return p.planet; });
    if (!supplied || !find_row(impl.control->players, winner, [](const auto& p) { return p.player; }))
        return invalid<void>("invalid tactical persistence winner");
    auto& records = impl.control->planets[static_cast<std::size_t>(supplied - impl.control->planets.data())].built_structures;
    const auto before = records.size(); fix_built_structures(records, winner);
    if (records.size() == before) return core::Result<void>::success();
    impl.dirty[9] = true;
    impl.refresh_snapshot();
    return core::Result<void>::success();
}

core::Result<void> GalacticSession::apply_control_battle(const ControlBattleReturn& returned) {
    auto& impl = *impl_;
    if (!impl.control) return core::Result<void>::success();
    const auto* supplied = find_row(impl.control->planets, returned.planet, [](const auto& p) { return p.planet; });
    const auto known = [&](PlayerId id) { return find_row(impl.control->players, id, [](const auto& p) { return p.player; }); };
    if (!supplied || !known(returned.invader) || !known(returned.defender) || returned.invader == returned.defender
        || !known(returned.winner) // WGM-55: a story battle's winner may be neither side
        || returned.destroyed.size() > galactic_max_objects || returned.surviving_invaders.size() > galactic_max_objects
        || (!returned.land && !returned.surviving_invaders.empty()) || !ordered(returned.destroyed, [](auto id) { return id; })
        || std::any_of(returned.destroyed.begin(), returned.destroyed.end(),
            [&](auto id) { return id == 0 || id >= impl.next_id; }))
        return invalid<void>("invalid control battle return context");
    const auto index = static_cast<std::size_t>(supplied - impl.control->planets.data());
    auto planet = *supplied;
    std::set<EntityId> destroyed(returned.destroyed.begin(), returned.destroyed.end()), survivors;
    auto absent = impl.control->absent_forces;
    for (const auto id : returned.destroyed) {
        const auto it = std::lower_bound(absent.begin(), absent.end(), id);
        if (it == absent.end() || *it != id) absent.insert(it, id);
    }
    if (absent.size() > galactic_max_objects) return invalid<void>("control result exceeds absent roster budget");
    for (const auto& force : returned.surviving_invaders) {
        const auto& traits = impl.setup.fleet_control;
        const bool transport = traits && std::any_of(traits->types.begin(), traits->types.end(),
            [&](const auto& row) { return row.type == force.type && row.transport; });
        if (force.id == 0 || force.owner != returned.invader || !type(*impl.control, force.type)
            || !transport || destroyed.contains(force.id)
            || std::binary_search(impl.control->absent_forces.begin(), impl.control->absent_forces.end(), force.id)
            || !survivors.insert(force.id).second)
            return invalid<void>("invalid control invasion survivor");
        bool live = std::find(planet.landed.begin(), planet.landed.end(), force) != planet.landed.end();
        for (const auto& [id, handle] : impl.fleets) {
            (void)id; const auto& fleet = impl.registry.get<session_detail::FleetData>(handle);
            if (fleet.owner == force.owner && fleet.orbit == returned.planet
                && std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == force.id && member.type == force.type; })) live = true;
        }
        if (!live) return invalid<void>("invasion survivor is not a live source identity at the conflict planet");
    }
    struct Killer { PlayerId& value; ~Killer() { value = {}; } } killer{impl.starbase_killer};
    impl.starbase_killer = returned.station_killer;
    std::vector<EntityId> departed;
    std::vector<SurfaceForce> arrived;
    for (const auto& force : planet.landed) if (destroyed.contains(force.id)) departed.push_back(force.id);
    std::erase_if(planet.landed, [&](const auto& force) { return destroyed.contains(force.id); });
    // WGM-57/60: returned levels can decrease; land victory replaces military
    // presence through surviving transport identities, not a political assignment.
    if (returned.land && returned.winner == returned.invader) {
        planet.ground_base = {};
        if (planet.starbase.owner == returned.defender) planet.starbase = {};
        planet.special_control.clear(); planet.production_owner = {};
        impl.clear_control_structures(index);
        // WGM-62/140 (#13093): the living transports of a player who leaves the surface wait for that departure behind the invader's
        // and take none of its places.
        std::vector<SurfaceForce> leaving;
        for (const auto& force : planet.landed) if (force.owner != returned.invader) {
            if (force.owner == returned.surface_retreat) leaving.push_back(force); else departed.push_back(force.id);
        }
        std::erase_if(planet.landed, [&](const auto& force) { return force.owner != returned.invader; });
        for (const auto& force : returned.surviving_invaders) {
            if (planet.landed.size() >= impl.control->max_ground_forces) break;
            if (std::none_of(planet.landed.begin(), planet.landed.end(), [&](const auto& row) { return row.id == force.id; })) {
                planet.landed.push_back(force); arrived.push_back(force);
            }
        }
        planet.landed.insert(planet.landed.end(), leaving.begin(), leaving.end());
    } else if (!returned.land && planet.starbase.owner == (returned.station_owner ? returned.station_owner : returned.defender)) {
        const auto fought = planet.starbase;
        planet.starbase.level = std::min(planet.starbase.level, returned.station_level);
        if (!planet.starbase.level) planet.starbase = {};
        // WGP-98 / WAR-43a: a starbase shot down to none is one campaign death of its type. The station has no galactic
        // identity, so apply_battle_losses never sees it. The production row still names the type here.
        if (fought.level && !planet.starbase.level && returned.station_destroyer && impl.production) {
            const auto row = std::find_if(impl.production->planets.begin(), impl.production->planets.end(),
                [&](const auto& candidate) { return candidate.planet == returned.planet; });
            if (row != impl.production->planets.end()) impl.record_death(fought.owner, returned.station_destroyer, row->starbase_type);
        }
        // WAR-43 / WGM-188: the destroyed base takes the planet's space specials with it, through the ordinary special removal.
        // A yard whose stand-in died in this battle stays for apply_battle_losses (same return, right after): it is a scored
        // death with the enemy as killer and tells the loss story, as before the clear existed (#9990).
        if (returned.clear_space_structures && !planet.starbase.level) impl.clear_control_structures(index, ProductionDomain::space, nullptr, &destroyed);
    }
    if (returned.land) fix_built_structures(planet.built_structures, returned.winner);
    std::erase_if(planet.ground_layout, [&](const auto& row) { return std::find(departed.begin(), departed.end(), row.object) != departed.end(); });
    if (returned.land && returned.winner == returned.invader) planet.ground_layout.clear();
    impl.control->planets[index] = std::move(planet);
    impl.unpublish_surface_departures(returned.planet, departed);
    impl.publish_surface_arrivals(returned.planet, arrived);
    impl.return_losses.clear();
    impl.noting_return_losses = true;
    for (auto id : returned.destroyed) impl.lose_actor(id);
    impl.noting_return_losses = false;
    for (const auto& force : impl.control->planets[index].landed)
        impl.relocate_actor(force.id, force.owner, returned.planet, returned.planet);
    impl.control->absent_forces = std::move(absent);
    std::vector<GalacticEvent> return_events;
    impl.update_production_control(index, impl.completed_tick, return_events,
        returned.land && returned.winner == returned.invader);
    impl.sync_observer_control(index); // cleared bases and landed survivors reach the observer at once
    if (returned.land && returned.winner == returned.invader) {
        const auto& landed = impl.control->planets[index].landed;
        for (auto it = impl.fleets.begin(); it != impl.fleets.end();) {
            auto& fleet = impl.registry.get<session_detail::FleetData>(it->second);
            std::erase_if(fleet.members, [&](const auto& member) {
                return std::any_of(landed.begin(), landed.end(), [&](const auto& force) { return force.id == member.id; });
            });
            if (fleet.members.empty()) { impl.lose_actor(it->first); impl.registry.destroy(it->second); it = impl.fleets.erase(it); --impl.live_object_count; }
            else ++it;
        }
        PoliticalControlEffect effect; effect.planet = returned.planet; effect.stop_production = true;
        effect.old_owner = impl.control->state[index].current_player; effect.new_owner = effect.old_owner;
        impl.control_effects = {effect};
        // The callback may publish a snapshot of the committed return roster.
        impl.invalidate_income_inputs();
        impl.reconcile_income_source_order();
        if (impl.control_handler.ordinary) {
            const auto current_planets = impl.sorted_planets();
            if (auto applied = impl.control_handler.ordinary(impl.control_effects, current_planets); !applied) return applied;
        }
    }
    impl.dirty[9] = true;
    impl.dirty[static_cast<std::size_t>(StateSection::fleets)] = true;
    impl.invalidate_observer_projection();
    if (impl.setup.fleet_control) impl.dirty[static_cast<std::size_t>(StateSection::fleet_control)] = true;
    if (impl.setup.movement) impl.dirty[static_cast<std::size_t>(StateSection::movement)] = true;
    // Reconciliation already retained this return step's session controls.
    // Publish their events before the ordered military/production return events.
    std::vector<GalacticEvent> events(impl.snapshot->events().begin(), impl.snapshot->events().end());
    events.insert(events.end(), return_events.begin(), return_events.end());
    impl.snapshot = impl.make_snapshot(std::move(events));
    return impl.deliver_actor_changes();
}
} // namespace eawr::sim::galactic

namespace eawr::sim::galactic::detail {
void encode_control(std::vector<std::uint8_t>& bytes, const PoliticalControlSetup& s) {
    const auto count = [&](auto size) { put_u32(bytes, static_cast<std::uint32_t>(size)); };
    const auto flag = [&](bool value) { put_u8(bytes, value ? 1 : 0); };
    const auto fixed = [&](math::Fixed value) { put_i64(bytes, value.raw()); };
    const auto base = [&](const ControlBase& value) { put_u32(bytes, value.owner); put_u32(bytes, value.level); };
    fixed(s.change_seconds); put_u32(bytes, s.max_ground_forces);
    count(s.players.size());
    for (const auto& r : s.players) { put_u32(bytes, r.player); flag(r.neutral); flag(r.playable); put_u32(bytes, r.faction); }
    count(s.relations.size());
    for (const auto& r : s.relations) { put_u32(bytes, r.player); put_u32(bytes, r.other); flag(r.allied); }
    count(s.types.size());
    for (const auto& r : s.types) {
        put_u64(bytes, r.type); put_u8(bytes, r.signed_political_control ? 255 : r.political_control);
        if (r.signed_political_control) put_i64(bytes, *r.signed_political_control);
        flag(r.stealth); flag(r.ground_capable);
    }
    count(s.planets.size());
    for (const auto& p : s.planets) {
        put_u64(bytes, p.planet); put_u64(bytes, p.type);
        flag(p.surface_accessible); flag(p.retains_residual); flag(p.destroyed);
        base(p.ground_base); base(p.starbase);
        count(p.landed.size());
        for (const auto& r : p.landed) { put_u64(bytes, r.id); put_u64(bytes, r.type); put_u32(bytes, r.owner); }
        for (auto owner : p.production_owner) put_u32(bytes, owner);
        put_u32(bytes, p.leaning_player); fixed(p.leaning);
        count(p.special_control.size()); for (auto value : p.special_control) fixed(value);
        count(p.caps.size()); for (const auto& r : p.caps) { put_u32(bytes, r.player); put_u8(bytes, r.maximum); }
        count(p.transition_modifiers.size());
        for (const auto& r : p.transition_modifiers) { put_u32(bytes, r.category); put_u64(bytes, r.source); fixed(r.multiplier); put_u64(bytes, r.expires_frame); }
        fixed(p.capture_reward);
        count(p.built_structures.size());
        for (const auto& r : p.built_structures) {
            put_u64(bytes, r.type); fixed(r.position.x); fixed(r.position.y); fixed(r.position.z);
            put_u32(bytes, r.enable_level); put_u32(bytes, r.owner);
        }
        count(p.ground_layout.size());
        for (const auto& r : p.ground_layout) { put_u64(bytes, r.object); put_u32(bytes, r.marker); }
    }
    count(s.routes.size());
    for (const auto& r : s.routes) { put_u64(bytes, r.route); fixed(r.political_gain); }
    count(s.state.size());
    for (const auto& r : s.state) {
        put_u64(bytes, r.planet); flag(r.initialized);
        put_u32(bytes, r.current_player); put_u32(bytes, r.target_player); put_u32(bytes, r.controller); put_u32(bytes, r.orbital_player);
        fixed(r.current); fixed(r.target); flag(r.contested); flag(r.blockaded);
        fixed(r.political_income);
    }
    count(s.captured_types.size());
    for (const auto& r : s.captured_types) { put_u32(bytes, r.player); put_u64(bytes, r.type); }
    count(s.absent_forces.size()); for (auto id : s.absent_forces) put_u64(bytes, id);
    count(s.ground_capability_types.size());
    for (const auto& row : s.ground_capability_types) {
        put_u64(bytes, row.type); fixed(row.combat_power); flag(row.transport); flag(row.stays_in_transport);
    }
    count(s.ability_types.size());
    for (const auto& profile : s.ability_types) {
        put_u64(bytes, profile.type); count(profile.abilities.size());
        for (const auto& ability : profile.abilities) {
            flag(ability.protection); flag(ability.enabled); put_u32(bytes, ability.category); fixed(ability.multiplier);
        }
    }
    count(s.ability_sources.size());
    for (const auto& row : s.ability_sources) {
        put_u64(bytes, row.planet); put_u64(bytes, row.actor); put_u64(bytes, row.type);
        put_u32(bytes, row.ability); put_u32(bytes, row.owner);
    }
    // Sparse extension: absent producer and retained source keep the stock control identity.
    const auto retained = std::count_if(s.state.begin(), s.state.end(), [](const auto& row) { return row.alignment_multiplier.has_value(); });
    const auto terminated = std::count_if(s.planets.begin(), s.planets.end(), [](const auto& row) { return row.income_ability_terminated; });
    const auto tutorial = std::count_if(s.players.begin(), s.players.end(), [](const auto& row) { return row.tutorial; });
    if (!s.alignment_modifiers.empty() || retained || terminated || tutorial) {
        count(s.alignment_modifiers.size());
        for (const auto& row : s.alignment_modifiers) {
            put_u64(bytes, row.planet); put_u32(bytes, row.player); fixed(row.multiplier);
        }
        count(static_cast<std::size_t>(retained));
        for (const auto& row : s.state) if (row.alignment_multiplier) {
            put_u64(bytes, row.planet); fixed(*row.alignment_multiplier);
        }
    }
    if (terminated || tutorial) {
        count(static_cast<std::size_t>(terminated));
        for (const auto& row : s.planets) if (row.income_ability_terminated) put_u64(bytes, row.planet);
    }
    // WST-146: the tutorial players follow a terminated list, empty only when they follow.
    if (tutorial) {
        count(static_cast<std::size_t>(tutorial));
        for (const auto& row : s.players) if (row.tutorial) put_u32(bytes, row.player);
    }
}

core::Result<PoliticalControlSetup> decode_control(const std::span<const std::uint8_t> bytes) {
    sim::detail::Reader in(bytes); PoliticalControlSetup s;
    const auto fail = [&] { return core::Result<PoliticalControlSetup>::failure(diagnostic(diagnostic_codes::replay_malformed, "invalid political control extension")); };
    const auto fixed = [&](math::Fixed& value) { std::int64_t raw{}; if (!in.read_i64(raw)) return false; value = math::Fixed::from_raw(raw); return true; };
    const auto flag = [&](bool& value) { std::uint8_t raw{}; if (!in.read_u8(raw) || raw > 1) return false; value = raw != 0; return true; };
    const auto count = [&](std::uint32_t& value, std::size_t width, std::size_t limit = galactic_max_objects) {
        return in.read_u32(value) && value <= limit && std::size_t{value} * width <= in.remaining();
    };
    const auto base = [&](ControlBase& value) { return in.read_u32(value.owner) && in.read_u32(value.level); };
    std::uint32_t n{};
    if (!fixed(s.change_seconds) || !in.read_u32(s.max_ground_forces) || !count(n, 10, galactic_max_players)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        ControlPlayer r; if (!in.read_u32(r.player) || !flag(r.neutral) || !flag(r.playable) || !in.read_u32(r.faction)) return fail(); s.players.push_back(r);
    }
    if (!count(n, 9, galactic_max_players * galactic_max_players)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        ControlRelation r; if (!in.read_u32(r.player) || !in.read_u32(r.other) || !flag(r.allied)) return fail(); s.relations.push_back(r);
    }
    if (!count(n, 11)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        ControlType r;
        if (!in.read_u64(r.type) || !in.read_u8(r.political_control)) return fail();
        if (r.political_control == 255) {
            std::int64_t value{}; if (!in.read_i64(value)) return fail();
            r.political_control = 0; r.signed_political_control = value;
        }
        if (!flag(r.stealth) || !flag(r.ground_capable)) return fail();
        s.types.push_back(r);
    }
    if (!count(n, 80)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        ControlPlanet p; std::uint32_t nested{};
        if (!in.read_u64(p.planet) || !in.read_u64(p.type) || !flag(p.surface_accessible) || !flag(p.retains_residual)
            || !flag(p.destroyed) || !base(p.ground_base) || !base(p.starbase) || !count(nested, 20)) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) {
            SurfaceForce r; if (!in.read_u64(r.id) || !in.read_u64(r.type) || !in.read_u32(r.owner)) return fail(); p.landed.push_back(r);
        }
        if (!in.read_u32(p.production_owner[0]) || !in.read_u32(p.production_owner[1])
            || !in.read_u32(p.leaning_player) || !fixed(p.leaning) || !count(nested, 8, 3)) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) { math::Fixed value; if (!fixed(value)) return fail(); p.special_control.push_back(value); }
        if (!count(nested, 5, galactic_max_players)) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) { ControlCap r; if (!in.read_u32(r.player) || !in.read_u8(r.maximum)) return fail(); p.caps.push_back(r); }
        if (!count(nested, 28)) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) {
            ControlTransitionModifier r;
            if (!in.read_u32(r.category) || !in.read_u64(r.source) || !fixed(r.multiplier) || !in.read_u64(r.expires_frame)) return fail();
            p.transition_modifiers.push_back(r);
        }
        if (!fixed(p.capture_reward) || !count(nested, 40)) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) {
            TacticalBuiltStructure r;
            if (!in.read_u64(r.type) || !r.type || !fixed(r.position.x) || !fixed(r.position.y) || !fixed(r.position.z)
                || !in.read_u32(r.enable_level) || r.enable_level > 5 || !in.read_u32(r.owner) || !r.owner) return fail();
            p.built_structures.push_back(r);
        }
        if (!count(nested, 12)) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) {
            GroundLayoutEntry r;
            if (!in.read_u64(r.object) || !in.read_u32(r.marker)
                || (!p.ground_layout.empty() && p.ground_layout.back().object >= r.object)) return fail();
            p.ground_layout.push_back(r);
        }
        s.planets.push_back(std::move(p));
    }
    if (!count(n, 16)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) { ControlRoute r; if (!in.read_u64(r.route) || !fixed(r.political_gain)) return fail(); s.routes.push_back(r); }
    if (!count(n, 51)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        PlanetControl r;
        if (!in.read_u64(r.planet) || !flag(r.initialized) || !in.read_u32(r.current_player) || !in.read_u32(r.target_player)
            || !in.read_u32(r.controller) || !in.read_u32(r.orbital_player) || !fixed(r.current) || !fixed(r.target)
            || !flag(r.contested) || !flag(r.blockaded) || !fixed(r.political_income)) return fail();
        s.state.push_back(r);
    }
    if (!count(n, 12)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) { CapturedPlanetType r; if (!in.read_u32(r.player) || !in.read_u64(r.type)) return fail(); s.captured_types.push_back(r); }
    if (!count(n, 8)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) { EntityId id{}; if (!in.read_u64(id)) return fail(); s.absent_forces.push_back(id); }
    if (!count(n, 18) || (n && n != s.types.size())) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        GroundCapabilityType row;
        if (!in.read_u64(row.type) || row.type != s.types[i].type || !fixed(row.combat_power)
            || !flag(row.transport) || !flag(row.stays_in_transport)) return fail();
        s.ground_capability_types.push_back(row);
    }
    if (!count(n, 12)) return fail();
    std::size_t abilities{};
    for (std::uint32_t i = 0; i < n; ++i) {
        ControlAbilityType profile; std::uint32_t nested{};
        if (!in.read_u64(profile.type) || !count(nested, 14)) return fail();
        abilities += nested;
        if (abilities > galactic_max_objects) return fail();
        for (std::uint32_t j = 0; j < nested; ++j) {
            ControlAbility ability;
            if (!flag(ability.protection) || !flag(ability.enabled) || !in.read_u32(ability.category) || !fixed(ability.multiplier)) return fail();
            profile.abilities.push_back(ability);
        }
        s.ability_types.push_back(std::move(profile));
    }
    if (!count(n, 32)) return fail();
    for (std::uint32_t i = 0; i < n; ++i) {
        ControlAbilitySource row;
        if (!in.read_u64(row.planet) || !in.read_u64(row.actor) || !in.read_u64(row.type)
            || !in.read_u32(row.ability) || !in.read_u32(row.owner)) return fail();
        s.ability_sources.push_back(row);
    }
    if (in.remaining()) {
        if (!count(n, 20)) return fail();
        for (std::uint32_t i = 0; i < n; ++i) {
            ControlAlignmentModifier row;
            if (!in.read_u64(row.planet) || !in.read_u32(row.player) || !fixed(row.multiplier)) return fail();
            s.alignment_modifiers.push_back(row);
        }
        if (!count(n, 16, s.state.size())) return fail();
        PlanetId previous{};
        for (std::uint32_t i = 0; i < n; ++i) {
            PlanetId planet{}; Fixed value;
            if (!in.read_u64(planet) || planet <= previous || !fixed(value)) return fail();
            previous = planet;
            auto at = std::lower_bound(s.state.begin(), s.state.end(), planet,
                [](const auto& row, auto id) { return row.planet < id; });
            if (at == s.state.end() || at->planet != planet) return fail();
            at->alignment_multiplier = value;
        }
    }
    if (in.remaining()) {
        if (!count(n, 8, s.planets.size())) return fail();
        if (!n && !in.remaining()) return fail();
        PlanetId previous{};
        for (std::uint32_t i = 0; i < n; ++i) {
            PlanetId planet{};
            if (!in.read_u64(planet) || planet <= previous) return fail();
            previous = planet;
            auto at = std::lower_bound(s.planets.begin(), s.planets.end(), planet,
                [](const auto& row, auto id) { return row.planet < id; });
            if (at == s.planets.end() || at->planet != planet) return fail();
            at->income_ability_terminated = true;
        }
    }
    if (in.remaining()) {
        if (!count(n, 4, s.players.size()) || !n) return fail();
        for (std::uint32_t i = 0; i < n; ++i) {
            PlayerId player{};
            if (!in.read_u32(player)) return fail();
            const auto at = std::find_if(s.players.begin(), s.players.end(), [&](const auto& row) { return row.player == player; });
            if (at == s.players.end() || at->tutorial) return fail();
            at->tutorial = true;
        }
    }
    if (in.remaining()) return fail();
    return core::Result<PoliticalControlSetup>::success(std::move(s));
}
} // namespace eawr::sim::galactic::detail
