#pragma once
// docs/ui/ui-settings.md "Revised features file" (RF-01..RF-08): Data/XML/RevisedFeatures.xml says which Options > Tweaks
// settings are offered, their default and, for a mod, a fixed value. The player's own file is never changed by it: readers
// take a resolved copy (apply_revised_features), the Tweaks page writes choices through choose_tweak.
#include "eawr/presentation/ui/settings.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::vfs {
class Vfs;
}

namespace eawr::presentation::ui {

enum class RevisedFeature : std::uint8_t {
    selection_hotkeys,
    hover_owner_names,
    reinforcement_areas,
    animated_loading_background,
    fit_radar_to_galaxy,
    space_pauses_galactic,
    galactic_build_tray,
    energy_bars,
    pending_battle_retreat,
    gc_battle_colours,
    unit_icon_colours,
    cursor_size,
    space_fleet_grouping,
    modern_auto_resolve,
    auto_resolve_difficulty,
    untagged_story_events_mp, // no Tweaks row: the file only
};
inline constexpr std::size_t revised_feature_count = 16;

// The ids, the project's defaults and the values the original game has (RF-03), in the settings record's own integers.
struct RevisedFeatureSpec final {
    std::string_view id;
    int project_default{};
    int original{};
};
[[nodiscard]] const RevisedFeatureSpec& revised_feature_spec(RevisedFeature) noexcept;

struct RevisedFeatureRule final {
    bool offered{true};
    int default_value{};
    std::optional<int> fixed;
    bool default_from_mod{}; // a mod's file named Default: it outranks the other layer defaults (SelectionControls, tray layout)

    friend bool operator==(const RevisedFeatureRule&, const RevisedFeatureRule&) = default;
};

struct RevisedFeaturePolicy final {
    std::array<RevisedFeatureRule, revised_feature_count> rules{};
    std::vector<std::string> warnings;

    [[nodiscard]] const RevisedFeatureRule& rule(RevisedFeature feature) const noexcept {
        return rules[static_cast<std::size_t>(feature)];
    }
    // The player has no say: the row is hidden (not offered) or locked (fixed).
    [[nodiscard]] bool locked(RevisedFeature feature) const noexcept { return !rule(feature).offered || rule(feature).fixed; }
    // What a session takes when nobody chooses (a new multiplayer room, a feature without a Tweaks row).
    [[nodiscard]] int session_value(RevisedFeature feature) const noexcept {
        const RevisedFeatureRule& value = rule(feature);
        return value.offered ? value.fixed.value_or(value.default_value) : revised_feature_spec(feature).original;
    }
};

// The project's own rules, as the shipped file states them (a test keeps the two equal), except untagged_story_events_mp:
// the shipped file sets it on (owner 2026-12-11), the built-in value with no file stays the original rule's off.
[[nodiscard]] RevisedFeaturePolicy default_revised_features();
// RF-02: the Revised layer's file over the project rules, then every other layer's file per id. Bad files, ids and values
// are named in `warnings` and skipped.
[[nodiscard]] RevisedFeaturePolicy load_revised_features(const vfs::Vfs& filesystem);

// The settings every reader sees (RF-04). Apply to the stored record, never save the result.
void apply_revised_features(PlayerSettings& settings, const RevisedFeaturePolicy& policy);
// The value a Tweaks row shows for the stored record `settings`.
[[nodiscard]] int shown_tweak(const PlayerSettings& settings, const RevisedFeaturePolicy& policy, RevisedFeature feature);
// A Tweaks row's new value: stored as the player's choice. Ignored when locked or when the row already shows it.
void choose_tweak(PlayerSettings& settings, const RevisedFeaturePolicy& policy, RevisedFeature feature, int value);
// Defaults: back to untouched. A locked entry keeps the stored choice.
void reset_tweak(PlayerSettings& settings, const RevisedFeaturePolicy& policy, RevisedFeature feature);
// Copies one entry's stored choice (Apply and Accept commit the page's own fields only).
void commit_tweak(PlayerSettings& to, const PlayerSettings& from, RevisedFeature feature);

} // namespace eawr::presentation::ui
