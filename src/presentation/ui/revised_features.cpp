// RF-01..RF-08 (docs/ui/ui-settings.md, "Revised features file").
#include "eawr/presentation/ui/revised_features.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <span>

namespace eawr::presentation::ui {
namespace {

// The order of RevisedFeature. The original game's value is what an entry that is not offered takes (RF-03).
constexpr std::array<RevisedFeatureSpec, revised_feature_count> specs{{
    {"selection_hotkeys", 1, 0},
    {"hover_owner_names", 1, -1}, // -1: names in multiplayer only
    {"reinforcement_areas_only_while_placing", 1, 0},
    {"animated_loading_background", 1, 1}, // WGP-32: the loading planet's clip loops
    {"fit_radar_to_galaxy", 1, 0},
    {"space_pauses_galactic", 1, 0},
    {"galactic_build_tray", static_cast<int>(BuildTrayMode::replace_bar), static_cast<int>(BuildTrayMode::off)},
    {"energy_bars", 0, 0},
    {"pending_battle_retreat", 1, 0},
    {"gc_battle_colours", 0, 0},
    {"unit_icon_colours", 0, 0},
    {"cursor_size", 1, 1},
    {"space_fleet_grouping", 0, 0},
    {"modern_auto_resolve", 0, 0},
    {"auto_resolve_difficulty", 1, 1},
    {"untagged_story_events_mp", 0, 0},
}};

// Owner 12-28: the console is always there. A file written for the old switch keeps loading without a warning.
constexpr std::string_view retired_console_id = "developer_console";

constexpr std::string_view file_path = "data/xml/revisedfeatures.xml";

std::string trimmed_lower(const std::string_view value) {
    const auto first = value.find_first_not_of(core::xml_whitespace);
    if (first == std::string_view::npos) return {};
    return core::to_lower(std::string(value.substr(first, value.find_last_not_of(core::xml_whitespace) - first + 1)));
}

std::optional<bool> flag(const std::string& value) {
    if (value == "yes" || value == "true" || value == "on" || value == "1") return true;
    if (value == "no" || value == "false" || value == "off" || value == "0") return false;
    return std::nullopt;
}

std::optional<int> entry_value(const RevisedFeature feature, const std::string& value) {
    switch (feature) {
    case RevisedFeature::modern_auto_resolve:
        if (value == "original") return 0;
        if (value == "modern") return 1;
        return std::nullopt;
    case RevisedFeature::galactic_build_tray:
        if (value == "off") return static_cast<int>(BuildTrayMode::off);
        if (value == "tray") return static_cast<int>(BuildTrayMode::tray);
        if (value == "replace_bar") return static_cast<int>(BuildTrayMode::replace_bar);
        return std::nullopt;
    case RevisedFeature::gc_battle_colours:
        if (value == "faction") return 0;
        if (value == "player") return 1;
        return std::nullopt;
    case RevisedFeature::unit_icon_colours:
        if (value == "tinted") return 0;
        if (value == "frame_only") return 1;
        return std::nullopt;
    case RevisedFeature::cursor_size:
        if (value == "1") return 1;
        if (value == "2") return 2;
        if (value == "3") return 3;
        return std::nullopt;
    default:
        if (const auto on = flag(value)) return *on ? 1 : 0;
        return std::nullopt;
    }
}

// One <Feature> element over `rule`. `where` names the file for the warnings.
void apply_element(const data::XmlNode& node, const RevisedFeature feature, RevisedFeatureRule& rule, const bool mod,
                   const std::string& where, std::vector<std::string>& warnings) {
    for (const auto& attribute : node.attributes) {
        const std::string name = core::to_lower(attribute.name);
        if (name == "id") continue;
        const std::string value = trimmed_lower(attribute.value);
        const auto warn = [&] {
            warnings.push_back(where + ": " + std::string(revised_feature_spec(feature).id) + ": " + attribute.name + "=\""
                + attribute.value + "\" ignored");
        };
        if (name == "offered") {
            if (const auto offered = flag(value)) rule.offered = *offered;
            else warn();
        } else if (name == "default") {
            if (const auto parsed = entry_value(feature, value)) {
                rule.default_value = *parsed;
                rule.default_from_mod = mod;
            } else {
                warn();
            }
        } else if (name == "fixed") {
            if (const auto parsed = entry_value(feature, value)) rule.fixed = *parsed;
            else warn();
        } else {
            warn();
        }
    }
}

int* gameplay_int(PlayerSettings& settings, const RevisedFeature feature) {
    GameplaySettings& game = settings.gameplay;
    switch (feature) {
    case RevisedFeature::hover_owner_names: return &game.hover_owner_names;
    case RevisedFeature::galactic_build_tray: return &game.galactic_build_tray;
    case RevisedFeature::gc_battle_colours: return &game.gc_battle_colours;
    case RevisedFeature::unit_icon_colours: return &game.unit_icon_colours;
    case RevisedFeature::cursor_size: return &game.cursor_size;
    default: return nullptr;
    }
}

bool* gameplay_flag(PlayerSettings& settings, const RevisedFeature feature) {
    GameplaySettings& game = settings.gameplay;
    switch (feature) {
    case RevisedFeature::selection_hotkeys: return &settings.selection_hotkeys;
    case RevisedFeature::reinforcement_areas: return &game.reinforcement_areas_only_while_placing;
    case RevisedFeature::animated_loading_background: return &game.animated_loading_background;
    case RevisedFeature::space_fleet_grouping: return &game.space_fleet_grouping;
    case RevisedFeature::fit_radar_to_galaxy: return &game.fit_radar_to_galaxy;
    case RevisedFeature::space_pauses_galactic: return &game.space_pauses_galactic;
    case RevisedFeature::energy_bars: return &game.show_energy_bars;
    case RevisedFeature::modern_auto_resolve: return &game.modern_auto_resolve;
    case RevisedFeature::auto_resolve_difficulty: return &game.auto_resolve_difficulty;
    case RevisedFeature::pending_battle_retreat: return &game.pending_retreat_button;
    default: return nullptr;
    }
}

std::optional<int> stored(const PlayerSettings& settings, const RevisedFeature feature) {
    auto& writable = const_cast<PlayerSettings&>(settings); // the two accessors only hand out the field
    if (const int* value = gameplay_int(writable, feature)) return *value;
    if (const bool* value = gameplay_flag(writable, feature)) return *value ? 1 : 0;
    return std::nullopt;
}

void store(PlayerSettings& settings, const RevisedFeature feature, const int value) {
    if (int* field = gameplay_int(settings, feature)) *field = value;
    else if (bool* on = gameplay_flag(settings, feature)) *on = value != 0;
}

// RF-05: whether the stored value is the player's own. A value other than the project's default can only be a choice; a
// default value counts when the Tweaks page recorded it.
bool chosen(const PlayerSettings& settings, const RevisedFeature feature) {
    if (feature == RevisedFeature::selection_hotkeys) return settings.selection_hotkeys_authored;
    if (feature == RevisedFeature::galactic_build_tray) return settings.gameplay.galactic_build_tray >= 0;
    const auto& spec = revised_feature_spec(feature);
    return stored(settings, feature) != spec.project_default || settings.chosen_tweaks.contains(std::string(spec.id));
}

} // namespace

const RevisedFeatureSpec& revised_feature_spec(const RevisedFeature feature) noexcept {
    return specs[static_cast<std::size_t>(feature)];
}

RevisedFeaturePolicy default_revised_features() {
    RevisedFeaturePolicy policy;
    for (std::size_t index = 0; index < revised_feature_count; ++index) policy.rules[index].default_value = specs[index].project_default;
#ifdef EAWR_KIT_FLEET_GROUPING
    policy.rules[static_cast<std::size_t>(RevisedFeature::space_fleet_grouping)].default_value = 1;
#endif
    return policy;
}

RevisedFeaturePolicy load_revised_features(const vfs::Vfs& filesystem) {
    RevisedFeaturePolicy policy = default_revised_features();
    auto candidates = filesystem.candidates(file_path);
    if (!candidates) return policy;
    RevisedFeaturePolicy ours = policy;
    // The Revised layer first, then the others from low to high precedence.
    for (const bool mods : {false, true}) {
        for (auto candidate = candidates.value().rbegin(); candidate != candidates.value().rend(); ++candidate) {
            if ((candidate->layer_id != vfs::revised_layer_id) != mods) continue;
            const std::string where = "RevisedFeatures.xml (" + candidate->layer_id + ")";
            const auto document = data::load_document(filesystem, *candidate);
            if (!document) {
                policy.warnings.push_back(where + " ignored: " + document.error().message);
                continue;
            }
            for (const auto& node : document.value().root.children) {
                std::string id;
                for (const auto& attribute : node.attributes) {
                    if (core::to_lower(attribute.name) == "id") id = trimmed_lower(attribute.value);
                }
                if (node.name == "Feature" && id == retired_console_id) continue;
                const auto spec = std::find_if(specs.begin(), specs.end(), [&](const auto& value) { return value.id == id; });
                if (node.name != "Feature" || spec == specs.end()) {
                    policy.warnings.push_back(where + ": unknown entry \"" + (id.empty() ? node.name.str() : id) + "\" ignored");
                    continue;
                }
                const auto index = static_cast<std::size_t>(spec - specs.begin());
                // A mod's element replaces a lower mod's: it starts from our rule again.
                RevisedFeatureRule rule = mods ? ours.rules[index] : policy.rules[index];
                apply_element(node, static_cast<RevisedFeature>(index), rule, mods, where, policy.warnings);
                policy.rules[index] = rule;
            }
        }
        if (!mods) ours.rules = policy.rules;
    }
    return policy;
}

void apply_revised_features(PlayerSettings& settings, const RevisedFeaturePolicy& policy) {
    for (std::size_t index = 0; index < revised_feature_count; ++index) {
        const auto feature = static_cast<RevisedFeature>(index);
        const RevisedFeatureRule& rule = policy.rules[index];
        if (!rule.offered) {
            store(settings, feature, specs[index].original);
        } else if (rule.fixed) {
            store(settings, feature, *rule.fixed);
        } else if (!chosen(settings, feature)) {
            // These two already have a layer default of their own (SelectionControls.xml, the tray's layout file).
            const bool layered = feature == RevisedFeature::selection_hotkeys || feature == RevisedFeature::galactic_build_tray;
            if (!layered || rule.default_from_mod) store(settings, feature, rule.default_value);
        }
    }
}

int shown_tweak(const PlayerSettings& settings, const RevisedFeaturePolicy& policy, const RevisedFeature feature) {
    PlayerSettings resolved = settings;
    apply_revised_features(resolved, policy);
    if (feature == RevisedFeature::galactic_build_tray) {
        return static_cast<int>(galactic_build_tray_mode(resolved.gameplay, resolved.galactic_build_tray_layer_default,
            resolved.galactic_build_tray_replace_default));
    }
    return stored(resolved, feature).value_or(policy.session_value(feature));
}

void choose_tweak(PlayerSettings& settings, const RevisedFeaturePolicy& policy, const RevisedFeature feature, const int value) {
    // GBT-13: picking the tray's shown choice still makes it the player's own.
    if (policy.locked(feature)
        || (feature != RevisedFeature::galactic_build_tray && shown_tweak(settings, policy, feature) == value)) return;
    store(settings, feature, value);
    if (feature == RevisedFeature::selection_hotkeys) settings.selection_hotkeys_authored = true;
    else if (feature != RevisedFeature::galactic_build_tray)
        settings.chosen_tweaks.insert(std::string(revised_feature_spec(feature).id));
}

void reset_tweak(PlayerSettings& settings, const RevisedFeaturePolicy& policy, const RevisedFeature feature) {
    if (policy.locked(feature)) return;
    settings.chosen_tweaks.erase(std::string(revised_feature_spec(feature).id));
    if (feature == RevisedFeature::selection_hotkeys) {
        settings.selection_hotkeys = settings.selection_config.enabled;
        settings.selection_hotkeys_authored = false;
        return;
    }
    const PlayerSettings defaults;
    if (const auto value = stored(defaults, feature)) store(settings, feature, *value);
}

void commit_tweak(PlayerSettings& to, const PlayerSettings& from, const RevisedFeature feature) {
    if (const auto value = stored(from, feature)) store(to, feature, *value);
    if (feature == RevisedFeature::selection_hotkeys) to.selection_hotkeys_authored = from.selection_hotkeys_authored;
    const std::string id(revised_feature_spec(feature).id);
    if (from.chosen_tweaks.contains(id)) to.chosen_tweaks.insert(id);
    else to.chosen_tweaks.erase(id);
}

} // namespace eawr::presentation::ui
