#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::audio {

// Animation-driven sound (WLAN footsteps, walker hydraulics, vehicle motors).
// The original reads Data/XML/AnimationSFXMaps.txt: one tab-separated row per
// trigger, `SOUND <clip> <time> <SFXEvent>` or `SURFACE <clip> <time> <trigger> <bone>`.
// The clip is the .ala file stem. The time is in hundredths of an animation
// frame (ev_at-at_move_00 has 161 frames and its last row sits at 15145).
struct AnimationSfxRow final {
    bool surface{};          // SURFACE: the trigger names a SurfaceFX whose settings choose the sound
    std::uint32_t time{};    // hundredths of a frame
    std::string name;        // SFXEvent name (SOUND) or SurfaceFX trigger name (SURFACE)
    std::string bone;        // SURFACE only
    std::string key;         // lowercase name, so that playing a row never builds a string
};

using AnimationSfxMap = std::map<std::string, std::vector<AnimationSfxRow>, std::less<>>;

namespace detail {
[[nodiscard]] inline std::string animation_sfx_lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
} // namespace detail

// Unknown or malformed rows are skipped and counted in `skipped`. Rows of one clip stay in time order.
[[nodiscard]] inline AnimationSfxMap parse_animation_sfx_maps(const std::string_view text, std::size_t* skipped = nullptr) {
    AnimationSfxMap map;
    std::size_t bad = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        auto end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        const auto line = text.substr(at, end - at);
        at = end + 1;
        // Fields separate on any blank: one stock row has a space before its time where the others have a tab.
        std::vector<std::string_view> fields;
        for (std::size_t from = 0; from < line.size();) {
            while (from < line.size() && std::isspace(static_cast<unsigned char>(line[from]))) ++from;
            auto to = from;
            while (to < line.size() && !std::isspace(static_cast<unsigned char>(line[to]))) ++to;
            if (to > from) fields.push_back(line.substr(from, to - from));
            from = to;
        }
        if (fields.empty()) continue;
        const bool sound = fields[0] == "SOUND", surface = fields[0] == "SURFACE";
        if ((!sound && !surface) || fields.size() < (sound ? 4U : 5U)) {
            ++bad;
            continue;
        }
        AnimationSfxRow row;
        row.surface = surface;
        const auto time = fields[2];
        const auto parsed = std::from_chars(time.data(), time.data() + time.size(), row.time);
        if (parsed.ec != std::errc{} || parsed.ptr != time.data() + time.size()) {
            ++bad;
            continue;
        }
        row.name = std::string(fields[3]);
        row.key = detail::animation_sfx_lower(fields[3]);
        if (surface) row.bone = std::string(fields[4]);
        map[detail::animation_sfx_lower(fields[1])].push_back(std::move(row));
    }
    for (auto& [clip, rows] : map)
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    if (skipped) *skipped = bad;
    return map;
}

// The playback of one clip over one motion tick. Positions are in 1/`subdivisions` frame.
// `from` is nullopt-like -1 for the first tick of a clip started at its first frame: a row
// at time zero then fires. A clip that restarts or loops reports `to < from`.
struct AnimationClipSpan final {
    std::int64_t from{-1};
    std::int64_t to{};
};

// Calls `emit(row)` for every row crossed by the span, in playback order.
template<class Emit>
void animation_sfx_crossed(const std::vector<AnimationSfxRow>& rows, const AnimationClipSpan span,
                           const std::uint32_t subdivisions, Emit emit) {
    const auto at = [&](const AnimationSfxRow& row) {
        return static_cast<std::int64_t>(static_cast<std::uint64_t>(row.time) * subdivisions / 100U);
    };
    if (span.to >= span.from) {
        for (const auto& row : rows) {
            const auto position = at(row);
            if (position > span.from && position <= span.to) emit(row);
        }
        return;
    }
    // Wrapped: the rest of the clip after `from`, then its start up to `to` (a loop re-enters at zero).
    for (const auto& row : rows)
        if (at(row) > span.from) emit(row);
    for (const auto& row : rows)
        if (at(row) <= span.to) emit(row);
}

// The playback of a member's clip over one tick, or nothing when no row can have been passed.
// `continues` is false on the first tick of a clip (or of a new deploy clip): rows at its first frame fire. A clip
// that does not loop and moves backwards was restarted; a held pose passes nothing.
[[nodiscard]] inline std::optional<AnimationClipSpan> animation_clip_span(const bool continues, const std::int64_t before,
                                                                          const std::int64_t now, const bool loops) {
    if (!continues) return AnimationClipSpan{-1, now};
    if (now == before) return std::nullopt;
    if (now < before && !loops) return AnimationClipSpan{-1, now};
    return AnimationClipSpan{before, now};
}

// SurfaceFX sound table: the SoundFX_Name of each Surface_Settings row, by lowercase SurfaceFX name.
struct SurfaceSounds final {
    // lowercase row name -> SFXEvent name; an authored NONE is kept as an empty name and means silence
    std::map<std::string, std::string, std::less<>> by_surface;
};
using SurfaceSoundMap = std::map<std::string, SurfaceSounds, std::less<>>;

// WLEN-32 (debug build): the terrain material's surface number, as LandTerrain::surface_at reports it
// (the water plane override included), and the Surface_Settings row name it selects.
inline constexpr std::array<std::string_view, 19> surface_names{"default", "grass", "dirt", "snow", "water", "concrete", "mud",
    "ice", "lava", {}, {}, {}, "good_ground", "high_ground", "slow_ground", "damage_ground", "infantry_ground", {}, "space"};

// The row of this surface, else the `default` row; null when neither is authored or the chosen row says NONE.
[[nodiscard]] inline const std::string* surface_sound_name(const SurfaceSounds& sounds, const std::int32_t surface) {
    auto found = sounds.by_surface.end();
    if (surface >= 0 && static_cast<std::size_t>(surface) < surface_names.size())
        found = sounds.by_surface.find(surface_names[static_cast<std::size_t>(surface)]);
    if (found == sounds.by_surface.end()) found = sounds.by_surface.find(std::string_view("default"));
    return found == sounds.by_surface.end() || found->second.empty() ? nullptr : &found->second;
}

// A clip belongs to a model when its stem starts with the model's base name and an underscore.
[[nodiscard]] inline bool animation_clip_of_model(const std::string_view clip, const std::string_view model_base) {
    return !model_base.empty() && clip.size() > model_base.size() && clip.starts_with(model_base) && clip[model_base.size()] == '_';
}

} // namespace eawr::presentation::audio
