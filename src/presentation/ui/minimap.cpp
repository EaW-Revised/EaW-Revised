#include "eawr/core/from_chars.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/presentation/ui/faction_colour.hpp"
#include "eawr/core/text.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/data/tag_trace.hpp"

#include "eawr/data/xml.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>

namespace eawr::presentation::ui {
namespace {

constexpr std::string_view radar_map_path = "data/xml/radarmap.xml";
constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
constexpr std::string_view factions_path = "data/xml/factions.xml";

[[nodiscard]] std::string_view trim(std::string_view text) noexcept {
    return core::trim_view(text, core::xml_whitespace);
}

[[nodiscard]] bool same_name(const std::string_view a, const std::string_view b) noexcept {
    return core::iequals(a, b);
}

// The last child of that name wins, as later XML entries do.
[[nodiscard]] const data::XmlNode* last_child(const data::XmlNode& root, const std::string_view name) noexcept {
    const data::XmlNode* found = nullptr;
    for (const data::XmlNode& child : root.children) {
        if (same_name(child.name, name)) found = &child;
    }
    data::tag_trace::used(found);
    return found;
}

[[nodiscard]] std::optional<bool> boolean(const std::string_view text) noexcept {
    const std::string_view value = trim(text);
    if (same_name(value, "yes") || same_name(value, "true") || value == "1") return true;
    if (same_name(value, "no") || same_name(value, "false") || value == "0") return false;
    return std::nullopt;
}

[[nodiscard]] std::optional<double> number(std::string_view text) noexcept {
    text = trim(text);
    if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) text.remove_suffix(1);
    double value{};
    const auto [end, error] = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

// Numbers separated by commas and/or white space.
[[nodiscard]] std::vector<double> numbers(const std::string_view text) {
    std::vector<double> out;
    std::size_t start = 0;
    while (start < text.size()) {
        while (start < text.size() && (text[start] == ',' || text[start] == ' ' || text[start] == '\t'
                                       || text[start] == '\r' || text[start] == '\n')) {
            ++start;
        }
        std::size_t end = start;
        while (end < text.size() && text[end] != ',' && text[end] != ' ' && text[end] != '\t' && text[end] != '\r'
               && text[end] != '\n') {
            ++end;
        }
        if (end > start) {
            const auto value = number(text.substr(start, end - start));
            if (!value) return {};
            out.push_back(*value);
        }
        start = end;
    }
    return out;
}

[[nodiscard]] std::optional<data::ui::Rgba8> colour(const std::string_view text) {
    const std::vector<double> parts = numbers(text);
    if (parts.size() != 3 && parts.size() != 4) return std::nullopt;
    std::array<std::uint8_t, 4> bytes{0, 0, 0, 255};
    for (std::size_t index = 0; index < parts.size(); ++index) {
        if (parts[index] < 0.0 || parts[index] > 255.0 || parts[index] != std::floor(parts[index])) return std::nullopt;
        bytes[index] = static_cast<std::uint8_t>(parts[index]);
    }
    return data::ui::Rgba8{bytes[0], bytes[1], bytes[2], bytes[3]};
}

void fallback(MinimapSettings& settings, const std::string_view path, const std::string_view tag, const std::string_view why) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(diagnostic_codes::minimap_settings);
    diagnostic.severity = core::Severity::warning;
    diagnostic.message = std::string(tag) + " " + std::string(why) + "; the FoC value is used";
    diagnostic.logical_path = std::string(path);
    settings.diagnostics.push_back(std::move(diagnostic));
}

// PROVISIONAL (#8359): read a faction's `Coop_Player_Colours` list. A list that breaks a load rule is rejected whole (the
// faction then keeps the built-in colour family) with a diagnostic naming the faction and file.
void read_coop_colours(MinimapSettings& settings, const data::XmlNode& faction, const std::string_view faction_name,
                       const std::vector<data::ui::Rgba8>& own_colours) {
    const data::XmlNode* list = last_child(faction, "Coop_Player_Colours");
    if (list == nullptr) return;
    const auto reject = [&](const std::string& why) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::string(diagnostic_codes::coop_player_colours);
        diagnostic.severity = core::Severity::warning;
        diagnostic.message = "Faction " + std::string(faction_name) + " Coop_Player_Colours " + why
            + "; the built-in colour family is used";
        diagnostic.logical_path = list->source.logical_path;
        diagnostic.line = list->source.line;
        diagnostic.column = list->source.column;
        diagnostic.source_id = list->source.source_id;
        settings.diagnostics.push_back(std::move(diagnostic));
    };
    std::vector<data::ui::Rgba8> entries;
    for (const data::XmlNode& child : list->children) {
        if (!same_name(child.name, "Coop_Player_Colour")) continue;
        data::tag_trace::used(child);
        const auto parsed = colour(child.raw_text);
        if (!parsed) return reject("entry " + std::to_string(entries.size() + 1) + " is not 3 or 4 integers from 0 to 255");
        const auto same_rgb = [&](const data::ui::Rgba8& other) {
            return other.r == parsed->r && other.g == parsed->g && other.b == parsed->b;
        };
        if (std::any_of(entries.begin(), entries.end(), same_rgb))
            return reject("entry " + std::to_string(entries.size() + 1) + " repeats an earlier entry");
        if (std::any_of(own_colours.begin(), own_colours.end(), same_rgb))
            return reject("entry " + std::to_string(entries.size() + 1) + " equals the faction's own colour");
        entries.push_back(*parsed);
    }
    if (entries.size() > max_coop_player_colours)
        return reject("has " + std::to_string(entries.size()) + " entries, at most "
                      + std::to_string(max_coop_player_colours) + " are allowed");
    data::tag_trace::used(*list);
    if (!entries.empty()) settings.faction_coop_colours.emplace_back(std::string(faction_name), std::move(entries));
}

} // namespace

std::optional<RadarEventData> radar_event_data(const data::XmlNode* radar_map, const std::string_view name) {
    if (!radar_map || name.empty()) return std::nullopt;
    for (const auto& group : radar_map->children) {
        if (!same_name(group.name, "RadarMapEvents")) continue;
        for (const auto& entry : group.children) {
            const auto attribute = std::find_if(entry.attributes.begin(), entry.attributes.end(),
                [](const auto& a) { return same_name(a.name, "name"); });
            if (attribute == entry.attributes.end() || !same_name(attribute->value, name)) continue;
            data::tag_trace::used_attribute(entry, "name");
            RadarEventData result;
            result.name = attribute->value;
            if (const auto* n = last_child(entry, "Event_Model_Name")) result.model = std::string(trim(n->raw_text));
            if (const auto* n = last_child(entry, "Event_Model_Scale")) result.scale = number(n->raw_text).value_or(0.0);
            if (const auto* n = last_child(entry, "Event_Duration")) result.duration = number(n->raw_text).value_or(0.0);
            if (const auto* n = last_child(entry, "Event_Single_Instance")) result.singleton = boolean(n->raw_text).value_or(false);
            return result;
        }
    }
    return std::nullopt;
}

namespace {
// MM-20. Each entry starts from the `Default` entry and overrides the colours it names.
void read_passability_colours(MinimapSettings& settings, const data::XmlNode& layout) {
    constexpr std::array<std::pair<std::string_view, data::ui::Rgba8 MinimapPassabilityColours::*>, 7> names{{
        {"passability_steep", &MinimapPassabilityColours::steep},
        {"passability_water", &MinimapPassabilityColours::water},
        {"passability_obstacle", &MinimapPassabilityColours::obstacle},
        {"passability_wall", &MinimapPassabilityColours::wall},
        {"passability_impassable", &MinimapPassabilityColours::impassable},
        {"passability_infantryonly", &MinimapPassabilityColours::infantry_only},
        {"passability_clear", &MinimapPassabilityColours::clear}}};
    const auto attribute = [](const data::XmlNode& node) -> std::string_view {
        for (const auto& value : node.attributes) if (same_name(value.name, "name")) {
            data::tag_trace::used_attribute(node, value.name);
            return trim(value.value);
        }
        return {};
    };
    const auto apply = [&](const data::XmlNode& entry, MinimapPassabilityColours& out) {
        for (const auto& child : entry.children) {
            if (!same_name(child.name, "Color")) continue;
            const auto name = attribute(child);
            for (const auto& [wanted, member] : names) {
                if (!same_name(name, wanted)) continue;
                if (const auto parsed = colour(child.raw_text)) out.*member = *parsed;
            }
        }
    };
    MinimapPassabilityColours fallback_colours;
    for (const auto& entry : layout.children) {
        if (same_name(entry.name, "Passability_Color_Settings") && same_name(attribute(entry), "Default"))
            apply(entry, fallback_colours);
    }
    for (const auto& entry : layout.children) {
        if (!same_name(entry.name, "Passability_Color_Settings")) continue;
        const auto name = attribute(entry);
        auto colours = fallback_colours;
        apply(entry, colours);
        std::erase_if(settings.passability, [&](const auto& row) { return same_name(row.first, name); });
        settings.passability.emplace_back(std::string(name), colours);
    }
}
} // namespace

MinimapPassabilityColours minimap_passability(const MinimapSettings& settings, const std::int32_t environment) {
    constexpr std::array<std::string_view, 7> names{"Temperate", "Arctic", "Desert", "Forest", "Swamp", "Volcanic", "Urban"};
    const auto find = [&](const std::string_view name) -> const MinimapPassabilityColours* {
        for (const auto& row : settings.passability) if (same_name(row.first, name)) return &row.second;
        return nullptr;
    };
    if (environment >= 0 && environment < static_cast<std::int32_t>(names.size()))
        if (const auto* found = find(names[static_cast<std::size_t>(environment)])) return *found;
    const auto* fallback_colours = find("Default");
    return fallback_colours ? *fallback_colours : MinimapPassabilityColours{};
}

MinimapSettings minimap_settings(const data::XmlNode* radar_map, const data::XmlNode* game_constants,
                                 const data::XmlNode* factions, const bool land) {
    MinimapSettings settings;
    settings.land = land;
    if (factions != nullptr) {
        for (const data::XmlNode& faction : factions->children) {
            if (!same_name(faction.name, "Faction")) continue;
            const auto name = std::find_if(faction.attributes.begin(), faction.attributes.end(),
                [](const data::XmlAttribute& attribute) { return same_name(attribute.name, "Name"); });
            const data::XmlNode* node = last_child(faction, "Color");
            if (name == faction.attributes.end()) continue;
            data::tag_trace::used_attribute(faction, name->name);
            // MM-07/WNO-40: later faction definitions replace the earlier registry winner.
            std::erase_if(settings.faction_colours, [&](const auto& entry) { return same_name(entry.first, name->value); });
            std::erase_if(settings.faction_no_colorization, [&](const auto& entry) { return same_name(entry.first, name->value); });
            std::erase_if(settings.faction_coop_colours, [&](const auto& entry) { return same_name(entry.first, name->value); });
            std::erase_if(settings.faction_playable, [&](const auto& entry) { return same_name(entry.first, name->value); });
            if (const auto* playable = last_child(faction, "Is_Playable")) {
                if (const auto parsed = boolean(playable->raw_text)) settings.faction_playable.emplace_back(name->value, *parsed);
            }
            if (node != nullptr) {
                if (const auto parsed = colour(node->raw_text)) settings.faction_colours.emplace_back(name->value, *parsed);
            }
            if (const auto* unassigned = last_child(faction, "No_Colorization_Color")) {
                if (const auto parsed = colour(unassigned->raw_text)) settings.faction_no_colorization.emplace_back(name->value, *parsed);
            }
            std::vector<data::ui::Rgba8> own_colours;
            if (!settings.faction_colours.empty() && same_name(settings.faction_colours.back().first, name->value))
                own_colours.push_back(settings.faction_colours.back().second);
            if (!settings.faction_no_colorization.empty() && same_name(settings.faction_no_colorization.back().first, name->value))
                own_colours.push_back(settings.faction_no_colorization.back().second);
            read_coop_colours(settings, faction, name->value, own_colours);
        }
    }
    const data::XmlNode* layout = radar_map != nullptr ? last_child(*radar_map, "RadarMapSettings") : nullptr;
    if (radar_map != nullptr && layout == nullptr) fallback(settings, radar_map_path, "RadarMapSettings", "is absent");
    if (land) {
        // ET-T085. A missing land backdrop means no grid over the relief.
        settings.backdrop.clear();
        settings.fog = {0, 0, 0, 128}; // project fallback: half-dark terrain remains legible
        if (layout) {
            read_passability_colours(settings, *layout);
            if (const auto* node = last_child(*layout, "Land_Backdrop_Texture_Name"))
                settings.backdrop = std::string(trim(node->raw_text));
            if (const auto* node = last_child(*layout, "Land_FOW_Color")) {
                if (const auto parsed = colour(node->raw_text)) settings.fog = *parsed;
                else fallback(settings, radar_map_path, "Land_FOW_Color", "is not a colour");
            }
            if (const auto* node = last_child(*layout, "Land_Is_Guide_Rectangle")) {
                if (const auto parsed = boolean(node->raw_text)) settings.guide_rectangle = *parsed;
                else fallback(settings, radar_map_path, "Land_Is_Guide_Rectangle", "is not Yes or No");
            }
        }
    } else if (layout == nullptr) {
        for (const auto tag : {"Space_FOW_Color", "Space_Asteroid_Field_Color", "Space_Asteroid_Field_Border_Color"})
            fallback(settings, radar_map_path, tag, "is absent");
    } else {
        const auto read_colour = [&](const std::string_view tag, data::ui::Rgba8& destination) {
            if (const auto* node = last_child(*layout, tag)) {
                if (const auto parsed = colour(node->raw_text)) destination = *parsed;
                else fallback(settings, radar_map_path, tag, "is not a colour");
            } else fallback(settings, radar_map_path, tag, "is absent");
        };
        read_colour("Space_Asteroid_Field_Color", settings.field);
        read_colour("Space_Asteroid_Field_Border_Color", settings.field_border);
        if (const data::XmlNode* node = last_child(*layout, "Space_Backdrop_Texture_Name")) {
            if (!trim(node->raw_text).empty()) settings.backdrop = std::string(trim(node->raw_text));
        }
        if (const data::XmlNode* node = last_child(*layout, "Space_FOW_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.fog = *parsed;
            else fallback(settings, radar_map_path, "Space_FOW_Color", "is not a colour");
        } else fallback(settings, radar_map_path, "Space_FOW_Color", "is absent");
        if (const data::XmlNode* node = last_child(*layout, "Space_Is_Guide_Rectangle")) {
            if (const auto parsed = boolean(node->raw_text)) settings.guide_rectangle = *parsed;
            else fallback(settings, radar_map_path, "Space_Is_Guide_Rectangle", "is not Yes or No");
        }
        // MM-14: the space surface colour fills the background layer; the last entry wins.
        for (const data::XmlNode& child : layout->children) {
            if (!same_name(child.name, "Color")) continue;
            const auto name = std::find_if(child.attributes.begin(), child.attributes.end(),
                [](const data::XmlAttribute& attribute) { return same_name(attribute.name, "name"); });
            if (name == child.attributes.end() || !same_name(name->value, "space")) continue;
            data::tag_trace::used(child);
            data::tag_trace::used_attribute(child, name->name);
            if (const auto parsed = colour(child.raw_text)) settings.background = *parsed;
            else fallback(settings, radar_map_path, "Color name=\"space\"", "is not a colour");
        }
    }
    if (game_constants == nullptr) {
        for (const auto tag : {"Nebula_Effect_Color", "Radar_Selected_Units_Color", "Radar_Multiplayer_Enemy_Color"})
            fallback(settings, constants_path, tag, "is absent");
    }
    if (game_constants != nullptr) {
        if (const auto* node = last_child(*game_constants, "Nebula_Effect_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.nebula = *parsed;
            else fallback(settings, constants_path, "Nebula_Effect_Color", "is not a colour");
        } else fallback(settings, constants_path, "Nebula_Effect_Color", "is absent");
        if (const data::XmlNode* node = last_child(*game_constants, "Radar_Colorize_Selected_Units")) {
            if (const auto parsed = boolean(node->raw_text)) settings.colorize_selected = *parsed;
            else fallback(settings, constants_path, "Radar_Colorize_Selected_Units", "is not Yes or No");
        }
        if (const data::XmlNode* node = last_child(*game_constants, "Radar_Colorize_Multiplayer_Enemy")) {
            if (const auto parsed = boolean(node->raw_text)) settings.colorize_enemy = *parsed;
            else fallback(settings, constants_path, "Radar_Colorize_Multiplayer_Enemy", "is not Yes or No");
        }
        if (const data::XmlNode* node = last_child(*game_constants, "Radar_Multiplayer_Enemy_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.enemy = *parsed;
            else fallback(settings, constants_path, "Radar_Multiplayer_Enemy_Color", "is not a colour");
        } else fallback(settings, constants_path, "Radar_Multiplayer_Enemy_Color", "is absent");
        if (const data::XmlNode* node = last_child(*game_constants, "Radar_Selected_Units_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.selected = *parsed;
            else fallback(settings, constants_path, "Radar_Selected_Units_Color", "is not a colour");
        } else fallback(settings, constants_path, "Radar_Selected_Units_Color", "is absent");
        // Legacy #9305, WGUI-187: the colours the simplified-faction-colours option swaps in, and the neutral UI colour.
        // An absent or malformed value leaves the optional empty (the ordinary faction colour then stays).
        if (const data::XmlNode* node = last_child(*game_constants, "Player_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.player_colour = *parsed;
            else fallback(settings, constants_path, "Player_Color", "is not a colour");
        }
        if (const data::XmlNode* node = last_child(*game_constants, "Enemy_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.enemy_colour = *parsed;
            else fallback(settings, constants_path, "Enemy_Color", "is not a colour");
        }
        if (const data::XmlNode* node = last_child(*game_constants, "Occlusion_Silhouettes_Enabled")) {
            if (const auto parsed = boolean(node->raw_text)) settings.occlusion_silhouettes = *parsed;
            else fallback(settings, constants_path, "Occlusion_Silhouettes_Enabled", "is not Yes or No");
        }
        if (const data::XmlNode* node = last_child(*game_constants, "Use_Neutral_UI_Color")) {
            if (const auto parsed = boolean(node->raw_text)) settings.use_neutral_ui = *parsed;
            else fallback(settings, constants_path, "Use_Neutral_UI_Color", "is not Yes or No");
        }
        if (const data::XmlNode* node = last_child(*game_constants, "Neutral_UI_Color")) {
            if (const auto parsed = colour(node->raw_text)) settings.neutral_ui = *parsed;
            else fallback(settings, constants_path, "Neutral_UI_Color", "is not a colour");
        } else if (settings.use_neutral_ui) fallback(settings, constants_path, "Neutral_UI_Color", "is absent");
    }
    return settings;
}

MinimapSettings minimap_settings(const vfs::Vfs& filesystem, const bool land) {
    auto radar = data::load_document(filesystem, radar_map_path);
    auto constants = data::load_document(filesystem, constants_path);
    // WNO-40/43: expansion and mod factions share the authored registry, including Hutts.
    const auto registry = data::load_document(filesystem, "data/xml/factionfiles.xml");
    data::XmlNode faction_definitions;
    std::vector<std::pair<std::string, std::string>> missing_factions;
    if (registry) {
        for (const auto& entry : registry.value().root.children) {
            if (!same_name(entry.name, "File")) continue;
            data::tag_trace::used(&entry);
            const auto path = data::registry_include_path("data/xml/factionfiles.xml", trim(entry.raw_text));
            auto document = data::load_document(filesystem, path);
            if (!document) {
                missing_factions.emplace_back(path, document.error().message);
                continue;
            }
            for (auto& faction : document.value().root.children) faction_definitions.children.push_back(std::move(faction));
        }
    } else {
        auto factions = data::load_document(filesystem, factions_path);
        if (factions) faction_definitions = std::move(factions).value().root;
        else missing_factions.emplace_back(std::string(factions_path), factions.error().message);
    }
    MinimapSettings settings = minimap_settings(radar ? &radar.value().root : nullptr,
                                                constants ? &constants.value().root : nullptr,
                                                &faction_definitions, land);
    if (!radar) fallback(settings, radar_map_path, radar_map_path, "cannot be read (" + radar.error().message + ")");
    if (!constants) fallback(settings, constants_path, constants_path, "cannot be read (" + constants.error().message + ")");
    for (const auto& [path, why] : missing_factions) fallback(settings, path, "Faction", "cannot be read (" + why + ")");
    return settings;
}

std::optional<data::ui::Rgba8> faction_colour(const MinimapSettings& settings, const std::string_view faction,
                                            const bool no_colorization) {
    for (const auto& [name, value] : no_colorization ? settings.faction_no_colorization : settings.faction_colours) {
        if (same_name(name, faction)) return value;
    }
    return std::nullopt;
}

data::ui::Rgba8 neutral_faction_colour(const MinimapSettings& settings) {
    return faction_colour(settings, "Neutral").value_or(data::ui::Rgba8{100, 100, 100, 255});
}

std::optional<std::array<float, 3>> neutral_fog_colour(const MinimapSettings& settings) {
    const auto neutral = faction_colour(settings, "Neutral");
    if (!neutral) return std::nullopt;
    return std::array<float, 3>{neutral->r / 255.0F, neutral->g / 255.0F, neutral->b / 255.0F};
}

void TacticalColourInput::apply_relations(const sim::tactical::TacticalSnapshot& snapshot,
    const sim::tactical::PlayerId local, const sim::tactical::PlayerId owner) {
    if (campaign && simplified && owner != local && !snapshot.relations().hostile(local, owner)) simplified = false;
}

std::optional<data::ui::Rgba8> resolved_faction_colour(const MinimapSettings& settings, const std::string_view faction,
                                                       const std::string_view local_faction, const bool simplified_or_tutorial) {
    const auto own = faction_colour(settings, faction);
    const auto playable = std::find_if(settings.faction_playable.begin(), settings.faction_playable.end(),
        [&](const auto& entry) { return same_name(entry.first, faction); });
    switch (faction_colour_role(faction, local_faction, playable != settings.faction_playable.end() && playable->second,
                                simplified_or_tutorial)) {
    case FactionColourRole::player: return settings.player_colour ? settings.player_colour : own;
    case FactionColourRole::enemy: return settings.enemy_colour ? settings.enemy_colour : own;
    case FactionColourRole::ordinary: break;
    }
    return own;
}

std::optional<data::ui::Rgba8> select_box_colour(const MinimapSettings& settings, const std::string_view local_faction,
                                                 const bool simplified_or_tutorial) {
    if (settings.use_neutral_ui) return settings.neutral_ui;
    return resolved_faction_colour(settings, local_faction, local_faction, simplified_or_tutorial);
}

std::span<const data::ui::Rgba8> faction_coop_colours(const MinimapSettings& settings, const std::string_view faction) {
    for (const auto& [name, list] : settings.faction_coop_colours) {
        if (same_name(name, faction)) return list;
    }
    return {};
}

MinimapTypeLooks minimap_type_looks(const std::string_view type, const data::Catalog* objects) {
    MinimapTypeLooks looks;
    if (objects == nullptr || objects->find(type, data::Category::game_object) == nullptr) return looks;
    const auto resolved = objects->resolve_shared(type, data::Category::game_object);
    if (!resolved) return looks;
    const auto text = [&](const std::string_view tag) -> std::optional<std::string_view> {
        const data::EffectiveValue* value = resolved.value()->value(tag);
        if (value == nullptr) return std::nullopt;
        return trim(value->value.raw_text);
    };
    // ML-24 (#3631): a blank or TBD variant colour inherits from its parent.
    const auto inherited_colour = resolved.value()->single("No_Colorization_Color");
    if (const auto value = text("Is_Visible_On_Radar")) looks.visible = boolean(*value).value_or(looks.visible);
    if (const auto value = text("In_Background")) looks.background = boolean(*value).value_or(false);
    if (const auto value = text("Radar_Register_As_Foreground_Object")) looks.register_foreground = boolean(*value).value_or(false);
    if (const auto value = text("Radar_Clip_To_Visible_Region")) looks.clip_to_visible_region = boolean(*value).value_or(false);
    if (const auto value = text("Visible_On_Radar_When_Fogged")) looks.visible_when_fogged = boolean(*value).value_or(false);
    if (inherited_colour) looks.no_colorization = colour(trim(inherited_colour->value.raw_text));
    if (const auto value = text("Is_Visible_On_Enemy_Radar")) {
        looks.visible_to_enemy = boolean(*value).value_or(looks.visible_to_enemy);
    }
    // MM-16: an explicit empty name selects the point layer; an omitted name keeps the default icon.
    if (const auto value = text("Radar_Icon_Name")) looks.icon = std::string(*value);
    if (const auto value = text("Radar_Icon_Size")) {
        const std::vector<double> parts = numbers(*value);
        if (parts.size() == 2 && parts[0] > 0.0 && parts[1] > 0.0) {
            looks.size = {static_cast<float>(parts[0]), static_cast<float>(parts[1])};
        }
    }
    if (const auto value = text("Radar_Show_Facing")) looks.show_facing = boolean(*value).value_or(looks.show_facing);
    if (const auto value = text("Radar_Rotate_Icon")) looks.rotate_icon = boolean(*value).value_or(looks.rotate_icon);
    if (const auto value = text("Radar_Blip_Size")) {
        if (const auto parsed = number(*value); parsed && *parsed >= 0.0 && *parsed < 4294967296.0) {
            looks.point_size = static_cast<float>(*parsed);
        }
    }
    if (const auto value = text("Radar_Draw_To_Scale")) looks.draw_to_scale = boolean(*value).value_or(looks.draw_to_scale);
    if (const auto value = text("Radar_Icon_Scale_Space")) looks.space_scale = number(*value).value_or(looks.space_scale);
    if (const auto value = text("Radar_Icon_Scale_Land")) looks.land_scale = number(*value);
    // MM-21: the behaviour is what makes an object fog at all; initial knowledge is a separate flag.
    for (const std::string_view tag : {"Behavior", "LandBehavior", "SpaceBehavior"}) {
        if (const auto value = text(tag)) {
            const bool land = tag != "SpaceBehavior", space = tag != "LandBehavior";
            // Match complete behaviour names. A similarly named mod behaviour
            // must not make an otherwise fogged unit a live radar contact.
            auto remaining = *value;
            while (!remaining.empty()) {
                const auto end = remaining.find_first_of(", \t\n\r");
                const auto behaviour = remaining.substr(0, end);
                looks.hides_when_fogged |= land && same_name(behaviour, "HIDE_WHEN_FOGGED");
                looks.reinforcement_point |= land && same_name(behaviour, "REINFORCEMENT_POINT");
                looks.base_shield |= land && same_name(behaviour, "BASE_SHIELD");
                looks.space_obstacle |= space && same_name(behaviour, "SPACE_OBSTACLE");
                if (end == std::string_view::npos) break;
                remaining.remove_prefix(end + 1);
            }
        }
    }
    if (const auto value = text("Radar_Range_Icon_Name")) looks.range_icon = std::string(*value);
    const auto off = text("Base_Shield_Always_Off");
    if (looks.base_shield && !(off && boolean(*off).value_or(false))) {
        if (const auto value = text("Base_Shield_Radius")) looks.shield_radius = number(*value).value_or(0.0);
    }
    if (const auto value = text("Initial_State_Visible_Under_FOW")) looks.initially_known = boolean(*value).value_or(false);
    std::uint8_t kind = 1;
    for (const auto tag : {"Is_Asteroid_Field", "Is_Ion_Storm", "Is_Nebula"}) {
        if (const auto value = text(tag); value && boolean(*value).value_or(false)) {
            looks.hazard = true;
            looks.hazard_kind = static_cast<std::uint8_t>(looks.hazard_kind | kind);
        }
        kind = static_cast<std::uint8_t>(kind << 1U);
    }
    return looks;
}

std::optional<MinimapBlip> minimap_background(const MinimapBackground& object,
    const std::array<double, 3>& reference, const FixedCamera& camera, const MinimapExtents& extents) {
    if (object.icon.empty() || !std::isfinite(object.half_extent) || object.half_extent <= 0.0
        || extents.max_x <= extents.min_x || extents.max_y <= extents.min_y) return std::nullopt;
    using V = std::array<double, 3>;
    const auto cross = [](const V& a, const V& b) -> V {
        return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
    };
    const auto normalize = [](V v) -> std::optional<V> {
        const double n = std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
        if (!std::isfinite(n) || n <= 0.0) return std::nullopt;
        for (auto& x : v) x /= n;
        return v;
    };
    const auto forward = normalize({camera.target[0]-camera.eye[0], camera.target[1]-camera.eye[1],
                                    camera.target[2]-camera.eye[2]});
    if (!forward) return std::nullopt;
    const auto right = normalize(cross(*forward, {camera.up[0], camera.up[1], camera.up[2]}));
    if (!right) return std::nullopt;
    const V up = cross(*right, *forward);
    V delta{};
    for (std::size_t i = 0; i < 3; ++i) {
        delta[i] = object.position[i] - reference[i];
        if (!std::isfinite(delta[i])) return std::nullopt;
    }
    const auto dot = [&delta](const V& v) { return v[0]*delta[0]+v[1]*delta[1]+v[2]*delta[2]; };
    MinimapBlip result;
    result.icon = object.icon;
    result.centre = minimap_point(extents, dot(*right), dot(up));
    result.half_size = {2.0*object.half_extent/(extents.max_x-extents.min_x),
                        2.0*object.half_extent/(extents.max_y-extents.min_y)};
    return result;
}

MinimapExtents minimap_extents(const double min_x, const double max_x, const double min_y, const double max_y) noexcept {
    MinimapExtents extents;
    const double centre_x = (min_x + max_x) / 2.0;
    const double centre_y = (min_y + max_y) / 2.0;
    const double half = std::max({std::abs(max_x - min_x) / 2.0, std::abs(max_y - min_y) / 2.0, 1.0});
    extents.min_x = centre_x - half;
    extents.max_x = centre_x + half;
    extents.min_y = centre_y - half;
    extents.max_y = centre_y + half;
    extents.playable_min_x = std::min(min_x, max_x);
    extents.playable_max_x = std::max(min_x, max_x);
    extents.playable_min_y = std::min(min_y, max_y);
    extents.playable_max_y = std::max(min_y, max_y);
    return extents;
}

MinimapPoint minimap_point(const MinimapExtents& extents, const double x, const double y) noexcept {
    const double width = extents.max_x - extents.min_x;
    const double height = extents.max_y - extents.min_y;
    return {((x - extents.min_x) / width - 0.5) * 2.0, ((y - extents.min_y) / height - 0.5) * 2.0};
}

std::array<double, 2> minimap_world(const MinimapExtents& extents, const MinimapPoint point) noexcept {
    const double width = extents.max_x - extents.min_x;
    const double height = extents.max_y - extents.min_y;
    return {extents.min_x + (point.x / 2.0 + 0.5) * width, extents.min_y + (point.y / 2.0 + 0.5) * height};
}

const sim::tactical::UnitState* minimap_initial_identity(
    const std::span<const sim::tactical::UnitState> start, const sim::EntityId entity,
    const sim::tactical::TypeId type) noexcept {
    const auto found = std::find_if(start.begin(), start.end(), [=](const auto& unit) {
        return unit.entity_id == entity && unit.type_id == type;
    });
    return found == start.end() ? nullptr : &*found;
}

std::array<double, 2> minimap_world_half_size(const sim::math::Mat3x4& transform,
    const std::array<float, 3>& low, const std::array<float, 3>& high) noexcept {
    std::array<double, 2> result{};
    for (std::size_t row = 0; row < 2; ++row) for (std::size_t axis = 0; axis < 3; ++axis) {
        const double scale = static_cast<double>(transform.rows[row][axis].raw())
            / static_cast<double>(sim::math::Fixed::scale);
        result[row] += std::abs(scale) * static_cast<double>(high[axis] - low[axis]) * 0.5;
    }
    return result;
}

std::optional<MinimapSquadronPose> minimap_squadron_pose(
    const std::span<const MinimapSquadronMember> members) noexcept {
    if (members.empty() || !members.front().visible) return std::nullopt;
    MinimapSquadronPose pose;
    for (const auto& member : members) {
        pose.x += member.x;
        pose.y += member.y;
    }
    const auto count = static_cast<double>(members.size());
    pose.x /= count;
    pose.y /= count;
    pose.yaw_degrees = members.front().yaw_degrees;
    return pose;
}

std::array<double, 2> radar_clipped_position(const MinimapExtents& extents, const double x, const double y) noexcept {
    const auto clip = [](const double value, const double low, const double high) {
        const double margin = std::min(radar_clip_margin, (high - low) * 0.5);
        return std::clamp(value, low + margin, std::max(low + margin, high - margin));
    };
    return {clip(x, extents.playable_min_x, extents.playable_max_x), clip(y, extents.playable_min_y, extents.playable_max_y)};
}

std::vector<MinimapBlip> minimap_blips(const std::span<const MinimapUnit> units,
    const std::function<const MinimapTypeLooks&(std::string_view)>& looks, const MinimapExtents& extents,
    const MinimapSettings& settings, const std::span<const MinimapMemory> memories) {
    std::vector<MinimapBlip> blips;
    blips.reserve(units.size() + memories.size());
    const auto neutral = neutral_faction_colour(settings);
    const auto append = [&](const MinimapUnit* unit, const bool remembered) {
        const MinimapTypeLooks& type = looks(unit->type);
        // WHP-6: the live pass keeps a flagged obstacle's icon inside the playable bounds; admission is unchanged.
        const bool clip = !settings.land && !remembered && type.space_obstacle && type.clip_to_visible_region;
        const auto at = clip ? radar_clipped_position(extents, unit->x, unit->y) : std::array<double, 2>{unit->x, unit->y};
        const MinimapPoint centre = minimap_point(extents, at[0], at[1]);
        if (!std::isfinite(centre.x) || !std::isfinite(centre.y)
            || std::abs(centre.x) > 1.0 || std::abs(centre.y) > 1.0) return;
        MinimapBlip blip;
        blip.id = unit->id;
        blip.icon = type.icon;
        blip.centre = centre;
        blip.half_size = {type.size[0], type.size[1]};
        // MM-17: fixed icon size wins unless draw-to-scale was explicitly enabled.
        // Land can have a static map model without a live box. Retain the authored
        // icon size when the land scale or its physical dimensions are unavailable.
        if (!type.icon.empty() && type.draw_to_scale && (!settings.land || (type.land_scale
            && (unit->team || (unit->world_half_size[0] > 0 && unit->world_half_size[1] > 0))))) {
            const double scale = settings.land ? *type.land_scale : type.space_scale;
            const double x_extent = unit->team ? scale : unit->world_half_size[0] * scale;
            const double y_extent = unit->team ? scale : unit->world_half_size[1] * scale;
            blip.half_size = {x_extent * 2.0 / (extents.max_x - extents.min_x),
                y_extent * 2.0 / (extents.max_y - extents.min_y)};
        }
        blip.point_pixels = type.point_size >= 2.0F && type.point_size < 3.0F ? 2U : 1U;
        // MM-08: a facing icon turns by the facing less a quarter turn; the engine skips the turn for a
        // facing of exactly zero, as it does for a type without Radar_Show_Facing.
        if (type.show_facing && unit->yaw_degrees != 0.0) blip.rotation_degrees = unit->yaw_degrees - 90.0;
        blip.rotate_icon = type.rotate_icon;
        // MM-07: the owner's colour; the selection's colour for a selected unit.
        blip.colour = unit->selected && settings.colorize_selected ? settings.selected : unit->owner_colour;
        // Radar_Colorize_Multiplayer_Enemy (stock No): a hostile unit takes the enemy colour unless selected.
        if (settings.colorize_enemy && unit->hostile && !(unit->selected && settings.colorize_selected)) blip.colour = settings.enemy;
        // WNO-43: capture override follows selected recolouring, even under raw fog.
        if (unit->capture) blip.colour = minimap_capture_colour(*unit->capture, neutral);
        blip.remembered = remembered;
        blip.beacon = unit->beacon;
        blip.beacon_age = unit->beacon_age;
        // MM-24: the range quad uses world extents, independent of the marker size and yaw.
        const double radius = type.base_shield ? type.shield_radius : unit->deploy_radius;
        if (settings.land && !remembered && !type.range_icon.empty() && radius > 0 && std::isfinite(radius)) {
            MinimapBlip ring;
            ring.id = unit->id;
            ring.icon = type.range_icon;
            ring.centre = centre;
            ring.half_size = {2 * radius / (extents.max_x - extents.min_x), 2 * radius / (extents.max_y - extents.min_y)};
            ring.colour = blip.colour;
            ring.colour.a = 100;
            blips.push_back(std::move(ring));
        }
        blips.push_back(std::move(blip));
    };
    for (auto unit = units.rbegin(); unit != units.rend(); ++unit) {
        const auto& type = looks(unit->type);
        const auto& radar = unit->radar;
        // WNO-41: the authored flag/replay bypass exactly two early presentation gates.
        const bool visible = unit->team ? unit->team_radar_visible.value_or(type.visible) : type.visible;
        if (!visible || type.hazard || !radar.alive || radar.limbo) continue;
        if (!radar.capital_layer && (unit->x < extents.playable_min_x || unit->x > extents.playable_max_x
            || unit->y < extents.playable_min_y || unit->y > extents.playable_max_y)) continue;
        if (unit->hostile && (!type.visible_to_enemy || unit->in_nebula || radar.jammed || radar.stealthed
            || (!radar.display_enemies && !unit->capture))) continue;
        // MM-21: a land map object without the fog behaviour is never fogged.
        const bool map_object = settings.land && unit->map_object;
        const bool never_fogged = map_object && !type.hides_when_fogged;
        // WNO-41: local sight is fog sight here, and a type shown when fogged does not need it.
        if (!type.visible_when_fogged && !never_fogged && !radar.locally_visible && !radar.interdicted) {
            // MM-21: a capture point the player knows from the start shows as a grey memory until seen.
            // Its missing fade is the fog's own doing, so only a hidden model withholds the memory.
            if (map_object && type.initially_known && (unit->capture || type.reinforcement_point) && !radar.model_hidden
                && std::none_of(memories.begin(), memories.end(), [&](const auto& row) { return row.id == unit->id; })) {
                MinimapUnit known = *unit;
                if (known.capture) known.capture->raw_local_fog = true;
                known.selected = false;
                append(&known, true);
            }
            continue;
        }
        // The viewer fades what it does not see, which says nothing about a never-fogged object.
        if (!type.visible_when_fogged && !radar.replay && (radar.model_hidden || (radar.radar_faded && !never_fogged)))
            continue;
        // MM-17: model-free teams and empty-icon points have separate retail routes.
        if (!type.icon.empty() && !unit->team && radar.model_present == false) continue;
        if (never_fogged && unit->capture) {
            MinimapUnit live = *unit;
            live.capture->raw_local_fog = false;
            append(&live, false);
        } else append(&*unit, false);
    }
    // WNO-44: separate stored-model pass; live visibility and fogged-radar flags do not apply.
    for (auto memory = memories.rbegin(); memory != memories.rend(); ++memory) {
        const auto& type = looks(memory->type);
        // WNO-44: remembered admission does not repeat the live radar-type switch.
        if (!memory->previously_revealed || !memory->retained_model || type.hazard
            || (memory->hostile && (!type.visible_to_enemy || !memory->display_enemies))) continue;
        if (memory->x < extents.playable_min_x || memory->x > extents.playable_max_x
            || memory->y < extents.playable_min_y || memory->y > extents.playable_max_y) continue;
        MinimapUnit stored;
        stored.id = memory->id;
        stored.type = memory->type;
        stored.owner_colour = memory->capture_point ? neutral : memory->owner_colour;
        stored.x = memory->x;
        stored.y = memory->y;
        stored.yaw_degrees = memory->yaw_degrees;
        stored.world_half_size = memory->world_half_size;
        append(&stored, true);
    }
    return blips;
}

data::ui::Rgba8 minimap_capture_colour(const MinimapCaptureColour& capture, const data::ui::Rgba8 neutral) noexcept {
    if (capture.raw_local_fog) return neutral;
    const double progress = std::isfinite(capture.progress) ? std::clamp(capture.progress, 0.0, 1.0) : 0.0;
    const auto channel = [progress](const std::uint8_t old, const std::uint8_t next) {
        return static_cast<std::uint8_t>(std::lround(old + (static_cast<double>(next) - old) * progress));
    };
    return {channel(capture.old_colour.r, capture.new_colour.r), channel(capture.old_colour.g, capture.new_colour.g),
        channel(capture.old_colour.b, capture.new_colour.b), channel(capture.old_colour.a, capture.new_colour.a)};
}

data::ui::Rgba8 minimap_community_colour(const std::span<const MinimapPlayerColour> players,
    const sim::tactical::PlayerId owner, const sim::tactical::PlayerId local, const bool multiplayer,
    const data::ui::Rgba8 fallback) noexcept {
    const auto owned = std::find_if(players.begin(), players.end(), [owner](const auto& p) { return p.player == owner; });
    if (!multiplayer || owned == players.end() || owned->neutral || owned->team == 0xffffffffU) return fallback;
    const auto own = std::find_if(players.begin(), players.end(), [local](const auto& p) { return p.player == local; });
    if (own != players.end() && own->team == owned->team) return own->colour;
    const MinimapPlayerColour* representative = &*owned;
    for (const auto& player : players) {
        if (!player.neutral && player.team == owned->team && player.player < representative->player) representative = &player;
    }
    return representative->colour;
}

std::optional<MinimapPixelRect> minimap_point_pixels(const MinimapBlip& blip,
    const std::uint32_t width, const std::uint32_t height) noexcept {
    if (width == 0 || height == 0 || width > 4096 || height > 4096 || !blip.icon.empty()
        || !std::isfinite(blip.centre.x) || !std::isfinite(blip.centre.y)) return std::nullopt;
    const double x = std::trunc((blip.centre.x + 1.0) * 0.5 * width);
    const double y = std::trunc((1.0 - blip.centre.y) * 0.5 * height);
    if (x < 0.0 || y < 0.0 || x >= width || y >= height) return std::nullopt;
    const auto column = static_cast<std::uint32_t>(x), row = static_cast<std::uint32_t>(y);
    const auto size = blip.point_pixels == 2 ? 2U : 1U;
    return MinimapPixelRect{column, row, std::min(size, width - column), std::min(size, height - row)};
}

std::vector<std::uint8_t> minimap_hazards(const std::span<const MinimapHazard> hazards,
    const MinimapExtents& extents, const MinimapSettings& settings, const std::uint32_t width, const std::uint32_t height) {
    if (width == 0 || height == 0 || width > 4096 || height > 4096) return {};
    const auto count = static_cast<std::size_t>(width) * height;
    std::vector<std::uint8_t> fill(count), edge(count), rgba(count * 4);
    for (const auto& hazard : hazards) {
        if (!std::isfinite(hazard.x) || !std::isfinite(hazard.y) || !std::isfinite(hazard.x_extent)
            || !std::isfinite(hazard.y_extent) || hazard.x_extent <= 0 || hazard.y_extent <= 0) continue;
        const auto centre = minimap_point(extents, hazard.x, hazard.y);
        const double cx = std::trunc((centre.x + 1.0) * 0.5 * width);
        const double cy = std::trunc((1.0 - centre.y) * 0.5 * height);
        // The registered box extent is projected as a displacement, then halved for the ellipse.
        const double rx = std::max(1.0, hazard.x_extent * width / (extents.max_x - extents.min_x) * 0.5);
        const double ry = std::max(1.0, hazard.y_extent * height / (extents.max_y - extents.min_y) * 0.5);
        for (std::uint32_t y = 0; y < height; ++y) {
            const double dy = (y - cy) / ry;
            if (std::abs(dy) > 1.0) continue;
            const double reach = rx * std::sqrt(std::max(0.0, 1.0 - dy * dy));
            for (std::uint32_t x = 0; x < width; ++x) {
                if (std::abs(x - cx) <= reach) fill[static_cast<std::size_t>(y) * width + x] = 255;
            }
        }
    }
    const auto sample = [&](const std::uint32_t x, const std::uint32_t y) { return fill[static_cast<std::size_t>(y) * width + x]; };
    // WHZ-72: evaluate the predecessor differences in both vertical orientations, then OR.
    for (std::uint32_t y = 0; y < height; ++y) for (std::uint32_t x = 0; x < width; ++x) {
        const int value = sample(x, y);
        const int horizontal = x > 0 ? std::abs(value - sample(x - 1, y)) : 0;
        const auto threshold = [&](const int vertical) {
            const auto difference = static_cast<std::uint8_t>(horizontal + vertical);
            return difference > (2 * 128 / 3) ? difference : std::uint8_t{};
        };
        edge[static_cast<std::size_t>(y) * width + x] = static_cast<std::uint8_t>(
            threshold(y > 0 ? std::abs(value - sample(x, y - 1)) : 0)
            | threshold(y + 1 < height ? std::abs(value - sample(x, y + 1)) : 0));
    }
    const auto gaussian = [&](std::vector<std::uint8_t>& mask) {
        std::vector<std::uint8_t> output(count);
        constexpr std::array<unsigned, 3> weights{1, 2, 1};
        for (std::uint32_t y = 1; y + 1 < height; ++y) for (std::uint32_t x = 1; x + 1 < width; ++x) {
            unsigned sum = 0;
            for (std::uint32_t row = 0; row < 3; ++row) for (std::uint32_t column = 0; column < 3; ++column) {
                // The image filter's horizontal window starts at x; its centre is x + 1.
                const auto index = static_cast<std::size_t>(y + row - 1) * width + x + column;
                if (index < count) sum += mask[index] * weights[row] * weights[column];
            }
            output[static_cast<std::size_t>(y) * width + x] = static_cast<std::uint8_t>(sum / 16);
        }
        mask = std::move(output);
    };
    gaussian(fill);
    gaussian(edge);
    const std::array<std::uint8_t, 4> a{settings.field.r, settings.field.g, settings.field.b, settings.field.a};
    const std::array<std::uint8_t, 4> b{settings.field_border.r, settings.field_border.g, settings.field_border.b, settings.field_border.a};
    for (std::size_t index = 0; index < count; ++index) {
        if (fill[index] == 0 && edge[index] == 0) continue;
        const double coverage = fill[index] / 255.0;
        for (std::size_t channel = 0; channel < 4; ++channel) {
            double value;
            if (fill[index] && edge[index]) value = std::trunc(coverage * a[channel]) + (1.0 - coverage) * b[channel];
            else {
                const auto colour = fill[index] ? a[channel] : b[channel];
                value = channel == 3 ? colour * (fill[index] ? fill[index] : edge[index]) / 255.0 : colour;
            }
            rgba[index * 4 + channel] = static_cast<std::uint8_t>(std::clamp(value, 0.0, 255.0));
        }
    }
    return rgba;
}

std::optional<std::array<std::array<double, 2>, 4>> minimap_ground_corners(
    const FixedCamera& camera, const double height) {
    if (!camera.width || !camera.height || !std::isfinite(height)) return std::nullopt;
    using V3 = std::array<float, 3>;
    const auto cross = [](const V3& a, const V3& b) -> V3 {
        return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
    };
    const auto normalized = [](V3 v) -> std::optional<V3> {
        const float length = std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
        if (!std::isfinite(length) || length < 1.0e-6F) return std::nullopt;
        for (auto& value : v) value /= length;
        return v;
    };
    const auto forward = normalized({camera.target[0]-camera.eye[0], camera.target[1]-camera.eye[1],
                                    camera.target[2]-camera.eye[2]});
    if (!forward) return std::nullopt;
    const auto right = normalized(cross(*forward, camera.up));
    if (!right) return std::nullopt;
    const auto up = cross(*right, *forward);
    constexpr float degrees = 3.14159265358979323846F / 180.0F;
    const float tangent = std::tan(camera.vertical_fov_degrees * 0.5F * degrees);
    if (!std::isfinite(tangent) || tangent <= 0.0F) return std::nullopt;
    const float width = static_cast<float>(camera.width), viewport_height = static_cast<float>(camera.height);
    const float aspect = width / viewport_height;
    struct GroundRay { V3 origin; V3 direction; };
    const auto ray = [&](const float x, const float y) -> std::optional<GroundRay> {
        V3 direction{};
        for (std::size_t axis = 0; axis < 3; ++axis)
            direction[axis] = (*forward)[axis] + (*right)[axis] * (2.0F*x/width-1.0F) * tangent * aspect
                + up[axis] * (1.0F-2.0F*y/viewport_height) * tangent;
        // Render (x, up, -y) to source (x, y, up), matching the skirmish rays.
        return GroundRay{{camera.eye[0], -camera.eye[2], camera.eye[1]},
                       {direction[0], -direction[2], direction[1]}};
    };
    const std::array<std::array<float, 2>, 4> corners{
        {{0.0F, 0.0F}, {width, 0.0F}, {width, viewport_height}, {0.0F, viewport_height}}};
    std::array<std::array<double, 2>, 4> out{};
    std::array<std::array<double, 3>, 4> near_points{}, far_points{};
    std::array<double, 4> depths{};
    for (std::size_t index = 0; index < corners.size(); ++index) {
        const auto corner_ray = ray(corners[index][0], corners[index][1]);
        if (!corner_ray) return std::nullopt;
        const auto& origin = corner_ray->origin;
        const auto& direction = corner_ray->direction;
        // ray() has forward component one, so this parameter is camera depth.
        depths[index] = std::abs(direction[2]) > 1.0e-9F
            ? (height - origin[2]) / direction[2] : -1.0;
        out[index] = {origin[0] + depths[index] * direction[0], origin[1] + depths[index] * direction[1]};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            near_points[index][axis] = origin[axis] + camera.near_plane * direction[axis];
            far_points[index][axis] = origin[axis] + camera.far_plane * direction[axis];
        }
    }
    const auto plane_cut = [height](const auto& lower, const auto& upper) {
        const double dz = upper[2] - lower[2];
        if (std::abs(dz) < 1.0e-9) return std::array<double, 2>{};
        const double fraction = (height - lower[2]) / dz;
        return std::array<double, 2>{lower[0] + fraction * (upper[0] - lower[0]),
                                     lower[1] + fraction * (upper[1] - lower[1])};
    };
    // MM-09: an upper ray outside the frustum meets the far face's vertical
    // edge instead. A lower ray behind the near face replaces both edges.
    if (depths[0] < camera.near_plane || depths[1] < camera.near_plane
        || depths[0] > camera.far_plane || depths[1] > camera.far_plane) {
        out[0] = plane_cut(far_points[3], far_points[0]);
        out[1] = plane_cut(far_points[2], far_points[1]);
    }
    if (depths[2] < camera.near_plane || depths[3] < camera.near_plane) {
        out[0] = plane_cut(far_points[3], far_points[0]);
        out[1] = plane_cut(far_points[2], far_points[1]);
        out[2] = plane_cut(near_points[2], near_points[1]);
        out[3] = plane_cut(near_points[3], near_points[0]);
    }
    return out;
}

std::array<MinimapPoint, 4> minimap_guide(const std::array<std::array<double, 2>, 4>& ground,
                                          const MinimapExtents& extents, const bool rectangle) {
    std::array<std::array<double, 2>, 4> corners = ground;
    if (rectangle) {
        double min_x = ground[0][0];
        double max_x = ground[0][0];
        double min_y = ground[0][1];
        double max_y = ground[0][1];
        for (const auto& corner : ground) {
            min_x = std::min(min_x, corner[0]);
            max_x = std::max(max_x, corner[0]);
            min_y = std::min(min_y, corner[1]);
            max_y = std::max(max_y, corner[1]);
        }
        corners = {{{min_x, max_y}, {max_x, max_y}, {max_x, min_y}, {min_x, min_y}}};
    }
    std::array<MinimapPoint, 4> out{};
    for (std::size_t index = 0; index < corners.size(); ++index) {
        out[index] = minimap_point(extents, corners[index][0], corners[index][1]);
    }
    return out;
}

std::optional<std::array<MinimapPoint, 2>> minimap_clip(const MinimapPoint a, const MinimapPoint b) noexcept {
    // Liang-Barsky against the square -1..1.
    double from = 0.0;
    double to = 1.0;
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const std::array<std::pair<double, double>, 4> edges{
        {{-dx, a.x + 1.0}, {dx, 1.0 - a.x}, {-dy, a.y + 1.0}, {dy, 1.0 - a.y}}};
    for (const auto& [p, q] : edges) {
        if (p == 0.0) {
            if (q < 0.0) return std::nullopt;
            continue;
        }
        const double t = q / p;
        if (p < 0.0) {
            if (t > to) return std::nullopt;
            from = std::max(from, t);
        } else {
            if (t < from) return std::nullopt;
            to = std::min(to, t);
        }
    }
    return std::array<MinimapPoint, 2>{MinimapPoint{a.x + from * dx, a.y + from * dy}, MinimapPoint{a.x + to * dx, a.y + to * dy}};
}

void MinimapFog::resize(const std::uint32_t width, const std::uint32_t height) {
    if (width == width_ && height == height_) return;
    width_ = width;
    height_ = height;
    const std::size_t bytes = static_cast<std::size_t>(width) * height * 4U;
    front_.assign(bytes, 0);
    back_.assign(bytes, 0);
    next_row_ = 0;
    full_ = true;
    cleared_when_hidden_ = false;
    land_source_.reset();
}

std::uint8_t MinimapFogCells::visibility(const double x, const double y) const noexcept {
    if ((!values && !rows) || cell <= 0.0) return 0;
    const double column = std::floor((x - left) / cell);
    const double row = std::floor((top - y) / cell);
    if (column < 0.0 || row < 0.0 || column >= wide || row >= tall) return 0;
    if (rows) {
        const auto at = static_cast<std::size_t>(row);
        const auto offset = static_cast<std::size_t>(column);
        return at < rows->size() && (*rows)[at] && offset < (*rows)[at]->size() ? (*(*rows)[at])[offset] : 0;
    }
    const std::size_t index = static_cast<std::size_t>(row) * wide + static_cast<std::size_t>(column);
    return index < values->size() ? (*values)[index] : 0;
}

bool MinimapFog::advance_land(const MinimapExtents& extents, const MinimapFogCells& cells,
                              const data::ui::Rgba8 fog, const bool show) {
    if (!width_ || !height_) return false;
    // The terrain, observer and palette are fixed for the lifetime of this HUD.
    // Publication shares unchanged immutable rows even across different ticks.
    if (!full_ && !show && !land_source_) return false;
    if (show && cells.rows && land_source_ && land_source_->rows && *cells.rows == *land_source_->rows) return false;
    if (show) land_source_ = cells;
    else land_source_.reset();
    full_ = false;
    std::fill(front_.begin(), front_.end(), std::uint8_t{0});
    if (show) for (std::uint32_t row = 0; row < height_; ++row) {
        const double y = extents.max_y - (row + 0.5) * (extents.max_y - extents.min_y) / height_;
        if (y < extents.playable_min_y || y > extents.playable_max_y) continue;
        for (std::uint32_t col = 0; col < width_; ++col) {
            const double x = extents.min_x + (col + 0.5) * (extents.max_x - extents.min_x) / width_;
            if (x < extents.playable_min_x || x > extents.playable_max_x) continue;
            auto* pixel = front_.data() + (static_cast<std::size_t>(row) * width_ + col) * 4U;
            pixel[0] = fog.r;
            pixel[1] = fog.g;
            pixel[2] = fog.b;
            pixel[3] = static_cast<std::uint8_t>((fog.a * (255 - cells.visibility(x, y)) + 127) / 255);
        }
    }
    ++passes_;
    return true;
}

bool MinimapFog::advance(const MinimapExtents& extents, const std::span<const MinimapRevealer> revealers,
                         const data::ui::Rgba8 fog, const bool show) {
    return advance(extents, [revealers](const double x, const double y) {
        return std::any_of(revealers.begin(), revealers.end(), [&](const MinimapRevealer& revealer) {
            const double dx = x - revealer.x;
            const double dy = y - revealer.y;
            return dx * dx + dy * dy <= revealer.range * revealer.range;
        });
    }, fog, show);
}

bool MinimapFog::advance(const MinimapExtents& extents, const MinimapFogCells& cells, const data::ui::Rgba8 fog,
                         const bool show) {
    if (width_ == 0 || height_ == 0) return false;
    if (!show) {
        if (cleared_when_hidden_) return false;
        if (next_row_ == 0) std::fill(back_.begin(), back_.end(), std::uint8_t{0});
        const std::uint32_t last = full_ ? height_ : std::min(height_, next_row_ + rows_per_frame);
        next_row_ = last;
        full_ = false;
        if (next_row_ < height_) return true;
        front_.swap(back_);
        next_row_ = 0;
        ++passes_;
        cleared_when_hidden_ = true;
        return true;
    }
    cleared_when_hidden_ = false;
    if (next_row_ == 0) std::fill(back_.begin(), back_.end(), std::uint8_t{0});
    const std::uint32_t last = full_ ? height_ : std::min(height_, next_row_ + rows_per_frame);
    const double world_width = extents.max_x - extents.min_x;
    const double world_height = extents.max_y - extents.min_y;
    const bool has_grid = (cells.values || cells.rows) && cells.cell > 0.0;
    const double inv_cell = has_grid ? 1.0 / cells.cell : 0.0;
    const double inv_w = world_width / static_cast<double>(width_);
    const double inv_h = 1.0 / static_cast<double>(height_);
    for (std::uint32_t row = next_row_; row < last; ++row) {
        const double y = extents.min_y + (1.0 - static_cast<double>(row) * inv_h) * world_height;
        if (y < extents.playable_min_y || y > extents.playable_max_y) continue;
        const std::vector<std::uint8_t>* cell_row_ptr = nullptr;
        std::size_t flat_row_offset = 0;
        bool row_in_grid = false;
        if (has_grid) {
            const double cr = std::floor((cells.top - y) * inv_cell);
            if (cr >= 0.0 && cr < static_cast<double>(cells.tall)) {
                const auto r_idx = static_cast<std::size_t>(cr);
                if (cells.rows) {
                    if (r_idx < cells.rows->size() && (*cells.rows)[r_idx]) {
                        cell_row_ptr = (*cells.rows)[r_idx].get();
                        row_in_grid = true;
                    }
                } else if (cells.values) {
                    flat_row_offset = r_idx * cells.wide;
                    row_in_grid = true;
                }
            }
        }
        std::uint8_t* row_out = back_.data() + static_cast<std::size_t>(row) * width_ * 4U;
        for (std::uint32_t column = 0; column < width_; ++column) {
            const double x = extents.min_x + static_cast<double>(column) * inv_w;
            if (x < extents.playable_min_x || x > extents.playable_max_x) continue;
            bool revealed = false;
            if (row_in_grid) {
                const double cc = std::floor((x - cells.left) * inv_cell);
                if (cc >= 0.0 && cc < static_cast<double>(cells.wide)) {
                    const auto c_idx = static_cast<std::size_t>(cc);
                    if (cell_row_ptr) revealed = c_idx < cell_row_ptr->size() && (*cell_row_ptr)[c_idx] != 0;
                    else revealed = (flat_row_offset + c_idx) < cells.values->size() && (*cells.values)[flat_row_offset + c_idx] != 0;
                }
            }
            if (revealed) continue;
            std::uint8_t* texel = row_out + static_cast<std::size_t>(column) * 4U;
            texel[0] = fog.r;
            texel[1] = fog.g;
            texel[2] = fog.b;
            texel[3] = fog.a;
        }
    }
    next_row_ = last;
    full_ = false;
    if (next_row_ < height_) return true;
    front_.swap(back_);
    next_row_ = 0;
    ++passes_;
    return true;
}

bool MinimapFog::advance(const MinimapExtents& extents, const std::function<bool(double, double)>& revealed_at,
                         const data::ui::Rgba8 fog, const bool show) {
    if (width_ == 0 || height_ == 0) return false;
    if (!show) {
        if (cleared_when_hidden_) return false;
        if (next_row_ == 0) std::fill(back_.begin(), back_.end(), std::uint8_t{0});
        const std::uint32_t last = full_ ? height_ : std::min(height_, next_row_ + rows_per_frame);
        next_row_ = last;
        full_ = false;
        if (next_row_ < height_) return true;
        front_.swap(back_);
        next_row_ = 0;
        ++passes_;
        cleared_when_hidden_ = true;
        return true;
    }
    cleared_when_hidden_ = false;
    if (next_row_ == 0) std::fill(back_.begin(), back_.end(), std::uint8_t{0});
    const std::uint32_t last = full_ ? height_ : std::min(height_, next_row_ + rows_per_frame);
    const double world_width = extents.max_x - extents.min_x;
    const double world_height = extents.max_y - extents.min_y;
    for (std::uint32_t row = next_row_; row < last; ++row) {
        // The texel's corner in the world: row 0 is the top (largest Y).
        const double y = extents.min_y + (1.0 - static_cast<double>(row) / height_) * world_height;
        if (y < extents.playable_min_y || y > extents.playable_max_y) continue;
        for (std::uint32_t column = 0; column < width_; ++column) {
            const double x = extents.min_x + static_cast<double>(column) / width_ * world_width;
            if (x < extents.playable_min_x || x > extents.playable_max_x) continue;
            if (revealed_at(x, y)) continue;
            std::uint8_t* texel = back_.data() + (static_cast<std::size_t>(row) * width_ + column) * 4U;
            texel[0] = fog.r;
            texel[1] = fog.g;
            texel[2] = fog.b;
            texel[3] = fog.a;
        }
    }
    next_row_ = last;
    full_ = false;
    if (next_row_ < height_) return true;
    front_.swap(back_);
    next_row_ = 0;
    ++passes_;
    return true;
}

std::size_t MinimapFog::fogged() const noexcept {
    std::size_t count = 0;
    for (std::size_t index = 3; index < front_.size(); index += 4) count += front_[index] != 0 ? 1U : 0U;
    return count;
}

} // namespace eawr::presentation::ui
