#pragma once

#include "eawr/battle/start.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/console/battle.hpp"
#include "eawr/sim/tactical/content.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables.hpp"

#include <algorithm>
#include <map>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::live {

// Resolve wrapper and body names separately. An absent translation leaves
// the console's normal object-id fallback in place.
[[nodiscard]] inline std::string console_type_label(const data::Catalog& catalog,
    data::ui::TextLookup& lookup, std::string_view id) {
    const auto resolved = catalog.resolve_shared(id, data::Category::game_object);
    if (!resolved) return {};
    const auto* field = resolved.value()->value("Text_ID");
    if (!field) return {};
    const auto key = core::trim_view(field->value.raw_text, core::xml_whitespace);
    if (key.empty() || !lookup.contains(key)) return {};
    auto label = data::ui::to_utf8(lookup.text(key));
    if (core::trim_view(label, core::xml_whitespace).empty()) return {};
    return label;
}

// The command names a wrapper. Each physical body must have a model and a
// growing slot, including bodies which were absent from the starting forces.
[[nodiscard]] inline std::vector<console::BattleType> land_console_types(
    const sim::tactical::LandSessionContent& land, const sim::tactical::EconomyRules& economy,
    const units::UnitTables& tables, const std::set<sim::tactical::TypeId>& member_types,
    const std::map<std::string, std::string, std::less<>>& labels, std::ostream& notes) {
    std::vector<console::BattleType> types;
    for (const auto& binding : land.companies) {
        const auto& company = binding.company;
        if (!sim::tactical::land_console_company(land, binding, economy)) continue;
        if (company.id.empty() || battle::type_id(company.id) != binding.type) {
            notes << "land console: invalid company identity " << company.id << '\n';
            continue;
        }
        bool complete = true;
        for (std::size_t i = 0; i < binding.members.size(); ++i) {
            const auto& id = company.members[i].body_type();
            const auto* member = tables.find(id);
            if (!member || member->model_path.empty() || battle::type_id(member->id) != binding.members[i].type
                || !member_types.contains(binding.members[i].type)
                || (member->kind == units::UnitKind::squadron && !member->members.empty())) {
                notes << "land console: " << company.id << " cannot draw member " << id << '\n';
                complete = false;
                break;
            }
        }
        if (!complete) continue;
        // A loose body is listed by its own name; its wrapper id is only the loader's placement alias.
        const auto& name = company.direct_object ? company.members.front().type : company.id;
        if (std::any_of(types.begin(), types.end(), [&](const auto& seen) { return core::iequals(seen.name, name); })) continue;
        const auto display = labels.find(name);
        types.push_back({binding.type, name, true, true, display == labels.end() ? std::string{} : display->second});
    }
    return types;
}

// Use the pad loader's explicit replacement id, including when a mod gives
// the site and finished structure unrelated names. Availability at the cursor
// (capture, visibility, occupation and cooldown) is checked at command time.
inline void append_land_console_structures(std::vector<console::BattleType>& types,
    const sim::tactical::TacticalSetup& setup, const sim::tactical::TacticalContent& content,
    const units::UnitTables& tables, const std::set<sim::tactical::TypeId>& structure_types,
    const std::map<std::string, std::string, std::less<>>& labels, std::ostream& notes) {
    const auto& economy = content.economy;
    std::set<sim::tactical::TypeId> eligible;
    for (const auto& menu : economy.menus) {
        const auto* pad = economy.pads.point(menu.station);
        if (!pad || !pad->build_pad) continue;
        const bool capturable = pad->captures && std::binary_search(pad->affiliation.begin(), pad->affiliation.end(), menu.faction);
        const bool placed = std::any_of(setup.players.begin(), setup.players.end(), [&](const auto& player) {
            return player.commandable() && player.faction_id == menu.faction && economy.player(player.player_id)
                && std::any_of(setup.units.begin(), setup.units.end(), [&](const auto& unit) {
                    return unit.type_id == menu.station && (unit.owner == player.player_id || capturable);
                });
        });
        if (!placed) continue;
        for (const auto& option : menu.options) {
            const auto* child = economy.pads.child(option.type);
            if (child && sim::tactical::land_console_structure(content.land, economy, content.durability, content.abilities,
                    menu.station, menu.faction, child->constructed)) eligible.insert(child->constructed);
        }
    }
    for (const auto& row : content.land.console_structures)
        if (sim::tactical::land_console_freestanding(content.land, economy, content.durability, content.abilities, row.type))
            eligible.insert(row.type);
    for (const auto& unit : tables.units) {
        const auto id = battle::type_id(unit.id);
        if (!eligible.contains(id)) continue;
        if (unit.id.empty() || !structure_types.contains(id) || unit.model_path.empty() || unit.under_construction
            || unit.build_pad || unit.spawner || !unit.lua_script.empty() || !unit.members.empty()) {
            notes << "land console: unsupported structure " << unit.id << '\n';
            continue;
        }
        const auto display = labels.find(unit.id);
        types.push_back({id, unit.id, true, true, display == labels.end() ? std::string{} : display->second});
    }
}

} // namespace eawr::presentation::live
