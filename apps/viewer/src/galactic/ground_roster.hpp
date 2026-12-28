#pragma once
#include "land_tray_hud.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include "map_input.hpp"
#include "eawr/sim/galactic/production.hpp"
#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace eawr::viewer::galactic {
struct GroundCompany {
    ObjectId id{};
    sim::galactic::TypeId type{};
    bool enabled{};
    PlayerId owner{};
    bool stealth{}; // GHUD-S102: the company skips space combat, so its pad carries the stealth mark
};
// GHUD-S104: one landed company the player can count but not name. `kind` numbers its type among the surface's unknown
// types (first seen first); equal numbers are the same type.
struct UnknownCompany {
    std::uint32_t kind{};
    sim::galactic::UnknownUnitLook look;
    friend bool operator==(const UnknownCompany&, const UnknownCompany&) = default;
};
// GHUD-S68: one built ground special structure of the focused planet, in the planet's
// creation order (the structure row shows the list front to back).
struct GroundStructure {
    ObjectId id{};
    sim::galactic::TypeId type{};
    PlayerId owner{};
    bool sale_allowed{};
    bool sale_available{};
    sim::math::Fixed refund;
};
struct GroundRoster {
    bool accessible{}, contents_known{}, count_known{}, allied{};
    // The focused organize shell's "Base Layout" text (debug build, Update_Organization_Display): a destroyed planet
    // hides it; otherwise a second line reads UNKNOWN while the local player cannot see the ground force size.
    bool destroyed{}, size_known{};
    std::optional<std::size_t> count;
    std::vector<GroundCompany> companies;
    std::vector<UnknownCompany> unknown; // in landing order; empty when the contents are known
    // GHUD-S68: the planet's current land special-structure capacity, whether the local player
    // may see the built structures (observer `structures` knowledge), and those structures.
    std::size_t structure_capacity{};
    bool structures_known{};
    std::vector<GroundStructure> structures;
};
// The two text lines of the focused shell's `Text_Land_Fleet` component. Retail sets the first text to TEXT_BASE_LAYOUT
// and the second to TEXT_UNKNOWN or nothing; a destroyed planet (alternate index 8) hides the whole component.
struct BaseLayoutText {
    bool caption{}, unknown{};
    friend bool operator==(const BaseLayoutText&, const BaseLayoutText&) = default;
};
[[nodiscard]] inline BaseLayoutText base_layout_text(const GroundRoster& roster) noexcept {
    return roster.destroyed ? BaseLayoutText{} : BaseLayoutText{true, !roster.size_known};
}
// GHUD-S69: pad slot placement of landed companies, after the debug build's planet slot cleanup.
// `layout[slot]` is the company (index into the roster) shown on that pad. A company keeps its
// preferred slot when that is valid and not claimed earlier; every other company takes the first
// free slot, in roster order.
using PadLayout = std::vector<std::optional<std::size_t>>;
inline PadLayout place_pads(const std::vector<GroundCompany>& companies,
    const std::map<ObjectId, std::size_t>& preferred, const std::size_t slots) {
    PadLayout layout(slots);
    std::vector<std::size_t> pending;
    for (std::size_t index = 0; index < companies.size(); ++index) {
        const auto wanted = preferred.find(companies[index].id);
        if (wanted != preferred.end() && wanted->second < slots && !layout[wanted->second]) layout[wanted->second] = index;
        else pending.push_back(index);
    }
    for (const auto index : pending) {
        const auto free = std::find_if(layout.begin(), layout.end(), [](const auto& slot) { return !slot; });
        if (free == layout.end()) break; // More companies than pads: the surplus has no pad.
        *free = index;
    }
    return layout;
}
// Drop `company` on `target`: an empty pad takes it; an occupied pad pushes the neighbours towards
// the nearest free pad below the target first, else above it. False when no pad is free.
inline bool move_pad(PadLayout& layout, const std::size_t company, const std::size_t target) {
    if (target >= layout.size()) return false;
    for (auto& slot : layout) if (slot == company) slot.reset();
    if (!layout[target]) { layout[target] = company; return true; }
    for (std::size_t below = target; below-- > 0;) {
        if (layout[below]) continue;
        for (std::size_t at = below; at < target; ++at) layout[at] = layout[at + 1];
        layout[target] = company; return true;
    }
    for (std::size_t above = target + 1; above < layout.size(); ++above) {
        if (layout[above]) continue;
        for (std::size_t at = above; at > target; --at) layout[at] = layout[at - 1];
        layout[target] = company; return true;
    }
    return false;
}
// #10790: one publication's rows by planet, for a caller that asks for every planet. Without it each roster scans the
// observer, observation, control and production columns, so a pass over all planets grows with planets squared.
struct GroundRosterIndex {
    std::unordered_map<ObjectId, const sim::galactic::ObserverPlanet*> facts;
    std::unordered_map<ObjectId, const sim::galactic::ObservedPlanet*> knowledge; // the local player's rows
    std::unordered_map<ObjectId, const sim::galactic::ControlPlanet*> presence;
    std::unordered_map<ObjectId, const sim::galactic::PlanetProduction*> production;
};
[[nodiscard]] inline GroundRosterIndex ground_roster_index(const sim::galactic::GalacticSnapshot& snapshot, PlayerId local) {
    GroundRosterIndex index;
    // try_emplace keeps the first row of a planet, as the scans do.
    if (const auto& observer = snapshot.observer())
        for (const auto& row : observer->planets) index.facts.try_emplace(row.planet, &row);
    for (const auto& row : snapshot.observations())
        if (row.player == local) index.knowledge.try_emplace(row.planet, &row);
    if (const auto* control = snapshot.control())
        for (const auto& row : control->planets) index.presence.try_emplace(row.planet, &row);
    if (const auto& production = snapshot.production())
        for (const auto& row : production->planets) index.production.try_emplace(row.planet, &row);
    return index;
}
template <class Row>
[[nodiscard]] const Row* indexed_row(const std::unordered_map<ObjectId, const Row*>& rows, ObjectId planet) {
    const auto found = rows.find(planet);
    return found == rows.end() ? nullptr : found->second;
}
// WGUI-41: every identity is admitted by the observer's live transport list.
// Control supplies a type only for that exact identity/owner. Missing provider
// rows never become raw control-list contents (#2263/#1156).
inline GroundRoster ground_roster(const sim::galactic::GalacticSnapshot& snapshot,
    PlayerId local, ObjectId planet, const GroundRosterIndex* index = nullptr,
    const sim::galactic::UnknownUnitLookup& unknown_look = {}) {
    GroundRoster result;
    if (!snapshot.observer() || !snapshot.control()) return result;
    const auto& observer = *snapshot.observer();
    const auto player = std::find_if(observer.players.begin(), observer.players.end(),
        [local](const auto& row) { return row.player == local; });
    const sim::galactic::ObserverPlanet* facts = nullptr;
    const sim::galactic::ObservedPlanet* knowledge = nullptr;
    const sim::galactic::ControlPlanet* presence = nullptr;
    if (index) {
        facts = indexed_row(index->facts, planet);
        knowledge = indexed_row(index->knowledge, planet);
        presence = indexed_row(index->presence, planet);
    } else {
        for (const auto& row : observer.planets) if (row.planet == planet) { facts = &row; break; }
        for (const auto& row : snapshot.observations())
            if (row.player == local && row.planet == planet) { knowledge = &row; break; }
        for (const auto& row : snapshot.control()->planets) if (row.planet == planet) { presence = &row; break; }
    }
    if (player == observer.players.end() || !facts || !knowledge || !knowledge->discovered || !presence) return result;
    // GHUD-S68 / WGUI-34: capacity is authored data; the filled list needs structure knowledge.
    if (const auto& production = snapshot.production()) {
        const sim::galactic::PlanetProduction* row = nullptr;
        if (index) row = indexed_row(index->production, planet);
        else for (const auto& value : production->planets) if (value.planet == planet) { row = &value; break; }
        if (row) {
            result.structure_capacity = static_cast<std::size_t>(std::max<std::int64_t>(row->ground_slots, 0));
            result.structures_known = knowledge->knowledge.structures;
            if (result.structures_known) for (const auto& object : row->objects)
                if (object.domain == sim::galactic::ProductionDomain::ground
                    && object.kind == sim::galactic::ProductionKind::structure)
                {
                    const auto type = std::lower_bound(row->offers.begin(), row->offers.end(), object.type,
                        [](const auto& value, auto id) { return value.type < id; });
                    const bool have_type = type != row->offers.end() && type->type == object.type;
                    const auto admission = sim::galactic::ground_sale_admission(*row, local, object.id);
                    result.structures.push_back({object.id, object.type, object.owner,
                        admission == sim::galactic::ProductionAdmission::allowed,
                        admission == sim::galactic::ProductionAdmission::allowed || admission == sim::galactic::ProductionAdmission::locked,
                        have_type ? sim::galactic::ground_sale_refund(object, *type) : sim::math::Fixed{}});
                }
        }
    }
    result.destroyed = presence->destroyed;
    result.size_known = knowledge->knowledge.ground_count || knowledge->knowledge.ground_contents;
    result.accessible = presence->surface_accessible && !presence->destroyed;
    if (!result.accessible) return result;
    const auto allied = [](const auto& players, PlayerId a, PlayerId b) {
        if (a == b) return true;
        const auto p = std::find_if(players.begin(), players.end(), [a](const auto& row) { return row.player == a; });
        return p != players.end() && std::find(p->allies.begin(), p->allies.end(), b) != p->allies.end();
    };
    result.allied = allied(observer.players, local, facts->allegiance);
    result.contents_known = knowledge->knowledge.ground_contents;
    result.count_known = knowledge->knowledge.ground_count;
    if (result.count_known) result.count = static_cast<std::size_t>(std::count_if(
        facts->landed_transports.begin(), facts->landed_transports.end(),
        [](const auto& row) { return row.id && !row.delete_pending; }));
    if (!result.contents_known && !result.count_known) return result;
    std::vector<sim::galactic::TypeId> unknown_types;
    for (const auto& transport : facts->landed_transports) {
        if (!transport.id || transport.delete_pending || !allied(observer.players, facts->allegiance, transport.owner)) continue;
        const auto row = std::find_if(presence->landed.begin(), presence->landed.end(),
            [&](const auto& force) { return force.id == transport.id && force.owner == transport.owner; });
        if (row != presence->landed.end()) {
            // WGM-133 records the authored company type on its runtime transport.
            // Only this observer-admitted identity may supply its display type.
            const auto actors = snapshot.actor_records();
            const auto actor = std::lower_bound(actors.begin(), actors.end(), row->id,
                [](const auto& value, auto id) { return value.id < id; });
            const auto display_type = actor != actors.end() && actor->id == row->id && actor->owner == row->owner
                ? actor->original_type : row->type;
            if (!result.contents_known) {
                // GHUD-S104: only the number of its type leaves this loop, never the type or the company's identity.
                const auto kind = std::find(unknown_types.begin(), unknown_types.end(), display_type) - unknown_types.begin();
                if (static_cast<std::size_t>(kind) == unknown_types.size()) unknown_types.push_back(display_type);
                result.unknown.push_back({static_cast<std::uint32_t>(kind),
                    unknown_look ? unknown_look(display_type) : sim::galactic::UnknownUnitLook{}});
                continue;
            }
            const auto skip = snapshot.actor_combat_skip(row->id);
            result.companies.push_back({row->id, display_type, row->owner == local, row->owner, skip && skip.value()});
        }
    }
    return result;
}
} // namespace eawr::viewer::galactic
