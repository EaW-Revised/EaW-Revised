#pragma once

#include "eawr/core/object_type_crc.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/ui/production.hpp"
#include "eawr/units/unit_tables.hpp"

#include <map>
#include <set>
#include <span>
#include <string>

namespace eawr::presentation::godot_backend {

// PU-11: resolve once per battle table, never during button layout. The economy
// supplies the active campaign or multiplayer menus, including their faction groups.
class StationCardAffiliations {
public:
    void rebuild(const units::UnitTables& tables, const data::Catalog* catalog,
                 const std::span<const sim::tactical::StationMenu> menus) {
        lists_.clear();
        // PU-11: verified for both skirmish domains. Campaign keeps its seller list unfiltered.
        skirmish_ = !tables.campaign_scene;
        if (!skirmish_) return;
        std::set<sim::tactical::TypeId> offered;
        for (const auto& menu : menus) {
            if (!menu.station_producer) continue;
            for (const auto& option : menu.options) offered.insert(option.type);
        }
        const auto add = [&](const std::string& name, const std::string& affiliation) {
            const auto id = core::object_type_crc(name);
            if (!offered.erase(id)) return;
            auto list = affiliation;
            // Land companies have no UnitType row. Some physical land rows also
            // omit this field. Read the purchase object's own effective variant.
            if (list.empty() && tables.domain == sim::tactical::BattleDomain::land) {
                if (!catalog) return;
                const auto object = catalog->resolve(name, data::Category::game_object);
                if (!object) return;
                list = object.value().single_text("Affiliation");
            }
            lists_.emplace(id, list);
        };
        for (const auto& unit : tables.units) add(unit.id, unit.affiliation);
        for (const auto& company : tables.land_companies) add(company.id, {});
    }

    [[nodiscard]] const sim::tactical::StationMenu* menu(const sim::tactical::EconomyRules& economy,
        sim::tactical::TypeId station, sim::tactical::FactionId buyer, const sim::tactical::StationMenu* seller) const {
        return skirmish_ ? economy.menu(station, buyer) : seller;
    }

    [[nodiscard]] ui::BuildOptionState state(sim::tactical::TypeId type, sim::tactical::FactionId buyer,
        const sim::tactical::BuildOption* offer, ui::BuildOptionState current) const {
        if (!skirmish_) return current;
        const auto found = lists_.find(type);
        // Missing data keeps a disabled placeholder. A resolved empty list is neutral.
        if (found == lists_.end()) return {current.visible, false};
        if (!ui::station_card_affiliated(found->second, buyer)) return {false, false};
        if (!offer || !offer->available) current.enabled = false;
        return current;
    }

private:
    bool skirmish_{};
    std::map<sim::tactical::TypeId, std::string> lists_;
};

} // namespace eawr::presentation::godot_backend
