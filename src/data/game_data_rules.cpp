#include "game_data_rules.hpp"
#include "xml_internal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <string_view>
#include <utility>

namespace eawr::data {
namespace {

XmlNode* child(XmlNode& node, const std::string_view name) {
    return const_cast<XmlNode*>(child_named(node, name));
}

std::string text(const XmlNode& node, const std::string_view name) {
    const auto* found = child_named(node, name);
    return found ? trim(found->raw_text) : std::string{};
}

// `like`: an element to take the schema facts from, for a tag the node does not have yet.
void set(XmlNode& node, const std::string_view name, std::string value, const XmlNode* like = nullptr) {
    auto* found = child(node, name);
    if (found == nullptr) {
        XmlNode made;
        if (like) made = *like;
        else made.schema_status = SchemaStatus::known;
        made.name = std::string(name);
        made.source = node.source;
        found = &node.children.emplace_back(std::move(made));
    }
    if (trim(found->raw_text) != value) found->raw_text = std::move(value);
}

std::string name_of(const XmlNode& node) {
    for (const auto& attribute : node.attributes) if (ascii_iequals(attribute.name, "Name")) return trim(attribute.value);
    return {};
}

// GDR-02: "0.85" is "-0.15". Nullopt for a text that is no plain fraction below one.
std::optional<std::string> reduction_of(const std::string_view factor) {
    const auto point = factor.find('.');
    if (point == std::string_view::npos || factor.substr(0, point).find_first_not_of('0') != std::string_view::npos) return std::nullopt;
    const auto digits = factor.substr(point + 1);
    std::uint32_t value{};
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (digits.empty() || digits.size() > 8 || parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() || value == 0)
        return std::nullopt;
    std::uint32_t one = 1;
    for (std::size_t i = 0; i < digits.size(); ++i) one *= 10;
    auto rest = std::to_string(one - value);
    return "-0." + std::string(digits.size() - rest.size(), '0') + rest;
}

std::string underworld_star_bases() {
    std::string list;
    for (const std::string_view prefix : {"Skirmish_Underworld_Star_Base_", "Underworld_Star_Base_"})
        for (int level = 1; level <= 5; ++level) list += (list.empty() ? "" : ", ") + std::string(prefix) + std::to_string(level);
    return list;
}

void planet_rules(XmlNode& planet) {
    // GDR-01
    const auto authored = text(planet, "Special_Structures_Space");
    int slots{};
    const auto parsed = std::from_chars(authored.data(), authored.data() + authored.size(), slots);
    if (parsed.ec == std::errc{} && slots > 2) set(planet, "Special_Structures_Space", "2");
}

void upgrade_effect_rules(XmlNode& effect) {
    const auto id = name_of(effect);
    // GDR-02
    if (const auto reduction = reduction_of(text(effect, "Ability_Recharge_Bonus_Percentage")))
        set(effect, "Ability_Recharge_Bonus_Percentage", *reduction);
    if (!ascii_lower(id).starts_with("us_")) return;
    // GDR-03
    if (ascii_iequals(text(effect, "Activation_Style"), "Ground_Automatic")) set(effect, "Activation_Style", "Space_Automatic");
    // GDR-04
    if (ascii_iequals(text(effect, "Applicable_Unit_Categories"), "Structure") && text(effect, "Applicable_Unit_Types").empty()) {
        set(effect, "Applicable_Unit_Categories", {});
        set(effect, "Applicable_Unit_Types", underworld_star_bases());
    }
}

XmlNode* ability_entry(XmlNode& object, const std::string_view type) {
    auto* list = child(object, "Unit_Abilities_Data");
    if (!list) return nullptr;
    for (auto& entry : list->children) if (ascii_iequals(text(entry, "Type"), type)) return &entry;
    return nullptr;
}

class Rules final {
public:
    Rules(std::vector<Definition>& definitions, const std::unordered_set<std::string>& sources)
        : definitions_(definitions), sources_(sources) {}

    void run() {
        for (auto& definition : definitions_) {
            if (!ours(definition)) continue;
            if (definition.category == Category::ability) upgrade_effect_rules(definition.root);
            if (definition.category != Category::game_object) continue;
            if (ascii_iequals(definition.type_name, "Planet")) planet_rules(definition.root);
            if (ascii_iequals(definition.type_name, "UpgradeObject"))
                if (auto* effects = child(definition.root, "Abilities"))
                    for (auto& effect : effects->children) upgrade_effect_rules(effect);
        }
        hardpoints();
        single_values();
        luke_lucky_shot();
        pirate_frigates();
    }

private:
    [[nodiscard]] bool ours(const Definition& definition) const { return sources_.contains(definition.root.source.source_id); }

    [[nodiscard]] std::size_t index_of(const std::string_view id, const Category category = Category::game_object) const {
        const auto found = std::find_if(definitions_.begin(), definitions_.end(), [&](const Definition& definition) {
            return definition.category == category && ascii_iequals(definition.id, id) && ours(definition);
        });
        return static_cast<std::size_t>(found - definitions_.begin());
    }
    [[nodiscard]] XmlNode* find(const std::string_view id, const Category category = Category::game_object) {
        const auto index = index_of(id, category);
        return index == definitions_.size() ? nullptr : &definitions_[index].root;
    }

    void hardpoints() {
        // GDR-05
        auto* right = find("HP_Acclamator_Weapon_BR", Category::hardpoint);
        const auto* left = find("HP_Acclamator_Weapon_BL", Category::hardpoint);
        if (right && left) set(*right, "Damage_Type", text(*left, "Damage_Type"));
        // GDR-06
        for (int number = 0; number < 12; ++number) {
            const auto id = std::string("HP_Crusader_Gunship_") + (number < 10 ? "0" : "") + std::to_string(number);
            auto* gun = find(id, Category::hardpoint);
            if (gun && text(*gun, "Damage_Type").empty())
                set(*gun, "Damage_Type", "Damage_Corellian_Corvette", left ? child_named(*left, "Damage_Type") : nullptr);
        }
    }

    void single_values() {
        const auto fill = [&](const std::string_view id, const std::string_view tag, const std::string_view value) {
            auto* object = find(id);
            if (object && text(*object, tag).empty()) set(*object, tag, std::string(value));
        };
        fill("Crusader_Gunship", "Ship_Class", "corvette");                    // GDR-06
        fill("Wedge_XWing_Rogue", "Respawn_Whole_Team_When_Killed", "Yes");    // GDR-08
        fill("Dummy_Barrage_Target", "Immune_To_Damage", "True");              // GDR-11
        // GDR-07
        if (auto* defenders = find("Underworld_TIE_Defender_Squadron"))
            if (auto* shot = ability_entry(*defenders, "ION_CANNON_SHOT")) set(*shot, "Recharge_Seconds", "25.0");
        // GDR-12
        for (const std::string_view id : {"Pod_Walker", "Hutt_Pod_Walker"}) {
            auto* walker = find(id);
            if (!walker) continue;
            auto& children = walker->children;
            const auto wreck = [&](const XmlNode& node) { return ascii_iequals(node.name, "Death_Clone"); };
            const auto first = std::find_if(children.begin(), children.end(), wreck);
            if (first == children.end() || std::count_if(children.begin(), children.end(), wreck) != 1) continue;
            auto crushed = *first;
            crushed.raw_text = "Damage_Crush, Large_Explosion_Land";
            children.insert(first + 1, std::move(crushed));
        }
    }

    // GDR-09
    void luke_lucky_shot() {
        constexpr std::string_view own_ability = "Luke_Jedi_Lucky_Shot_Ability";
        auto* luke = find("Luke_Jedi_XWing");
        auto* squadron = find("Red_Squadron_Container");
        if (!luke || !squadron || child_named(*luke, "Abilities")) return;
        auto* shot = ability_entry(*luke, "LUCKY_SHOT");
        const auto* pattern = ability_entry(*squadron, "LUCKY_SHOT");
        const auto* effects = child_named(*squadron, "Abilities");
        if (!shot || !pattern || !effects) return;
        const auto name = text(*pattern, "GUI_Activated_Ability_Name");
        const auto effect = std::find_if(effects->children.begin(), effects->children.end(),
            [&](const XmlNode& node) { return ascii_iequals(name_of(node), name); });
        if (effect == effects->children.end()) return;
        shot->children = pattern->children;
        set(*shot, "GUI_Activated_Ability_Name", std::string(own_ability));
        auto own = *effects;
        own.children = {*effect};
        const auto rename = [&](XmlNode& node) {
            for (auto& attribute : node.attributes) if (ascii_iequals(attribute.name, "Name")) attribute.value = own_ability;
        };
        rename(own.children.front());
        luke->children.push_back(std::move(own));
        set(*luke, "Damage_Type", "Damage_Fighter");
        set(*luke, "Projectile_Damage", "10.0");
        if (auto* behavior = child(*luke, "SpaceBehavior"); behavior && behavior->raw_text.find("UNIT_AI") == std::string::npos) {
            constexpr std::string_view after = "TARGETING,";
            if (const auto at = behavior->raw_text.find(after); at != std::string::npos) behavior->raw_text.insert(at + after.size(), " UNIT_AI,");
        }
        if (const auto index = index_of(name, Category::ability); index != definitions_.size()) {
            auto definition = definitions_[index];
            definition.id = own_ability;
            rename(definition.root);
            definitions_.push_back(std::move(definition));
        }
    }

    // GDR-10
    void pirate_frigates() {
        const auto* frigate = find("Pirate_Frigate");
        auto* captain = find("Pirate_Frigate_Captain");
        if (frigate && captain && ascii_iequals(text(*captain, "Variant_Of_Existing_Type"), "Pirate_Frigate")) {
            // What the variant inherits becomes its own, without the three prices.
            std::vector<XmlNode> all;
            for (const auto& node : frigate->children) {
                const auto named = [&](const std::string_view name) { return ascii_iequals(node.name, name); };
                if (named("Override_Bounty_SP") || named("Override_Bounty_MP") || named("Tactical_Bribe_Cost") || child_named(*captain, node.name)) continue;
                all.push_back(node);
            }
            for (const auto& node : captain->children)
                if (!ascii_iequals(node.name, "Variant_Of_Existing_Type")) all.push_back(node);
            captain->children = std::move(all);
        }
        for (const std::string id : {"Pirate_Frigate_Leader", "Pirate_Frigate_Captain"}) {
            const auto wreck = id + "_Death_Clone";
            const auto shared = index_of("Pirate_Frigate_Death_Clone");
            const auto owner = index_of(id);
            if (shared == definitions_.size() || owner == definitions_.size() || index_of(wreck) != definitions_.size()) continue;
            auto* clone = child(definitions_[owner].root, "Death_Clone");
            if (!clone) continue;
            clone->raw_text = "Damage_Normal, " + wreck;
            auto own = definitions_[shared];
            own.id = wreck;
            for (auto& attribute : own.root.attributes) if (ascii_iequals(attribute.name, "Name")) attribute.value = wreck;
            set(own.root, "Scale_Factor", "0.25");
            own.registry_order = definitions_[owner].registry_order;
            own.definition_order = definitions_[owner].definition_order;
            definitions_.insert(definitions_.begin() + static_cast<std::ptrdiff_t>(owner) + 1, std::move(own));
        }
    }

    std::vector<Definition>& definitions_;
    const std::unordered_set<std::string>& sources_;
};

} // namespace

void apply_game_data_rules(std::vector<Definition>& definitions, const std::unordered_set<std::string>& game_sources) {
    if (!game_sources.empty()) Rules(definitions, game_sources).run();
}

std::vector<std::size_t> game_object_file_order(const std::vector<std::string>& files) {
    // The Underworld's hero files in this order, then the props of the base game, then the cinematics come last.
    constexpr std::array<std::string_view, 6> underworld{"units_hero_underworld_ig88.xml", "units_hero_underworld_bossk.xml",
        "units_hero_underworld_tyber_zann.xml", "units_land_underworld_disruptorinf.xml", "units_hero_underworld_silri.xml",
        "units_hero_underworld_urai_fen.xml"};
    const auto group = [&](const std::size_t place) -> std::size_t {
        const auto name = ascii_lower(files[place]);
        if (const auto hero = std::find(underworld.begin(), underworld.end(), name); hero != underworld.end())
            return 1 + static_cast<std::size_t>(hero - underworld.begin());
        if (name.starts_with("props_") && name != "props_felucia.xml") return 1 + underworld.size();
        return name.starts_with("cin_") ? 2 + underworld.size() : 0;
    };
    std::vector<std::size_t> order(files.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) { return group(a) < group(b); });
    // The skirmish build pads follow the star bases.
    const auto place_of = [&](const std::string_view name) {
        return std::find_if(order.begin(), order.end(), [&](const std::size_t place) { return ascii_iequals(files[place], name); });
    };
    const auto pads = place_of("GroundBuildablesSkirmish.xml");
    if (pads != order.end() && place_of("Starbases.xml") != order.end()) {
        const auto place = *pads;
        order.erase(pads);
        order.insert(place_of("Starbases.xml") + 1, place);
    }
    return order;
}

} // namespace eawr::data
