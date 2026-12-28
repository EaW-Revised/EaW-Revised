#pragma once

// #3989: the viewer's presentation hints in a skirmish battle save (checkpoint section 0x8000,
// docs/checkpoint-format.md "Skirmish battle saves"). The battle itself, its lobby setup included,
// is in the save's tactical sections; the hints hold only what the view needs to look the same
// after a load: the camera, the control groups, a label and the results-screen scoring state. They never decide the
// simulation, so a load whose hints are missing or unreadable keeps the battle and uses the map's own camera.
//
// Encoding: "EAWRSKH" and version byte 4, a u32 flag word (bit 0: camera present), then, when the camera is
// present, its block (battle_view_hints.hpp), the label as a u32 byte count and UTF-8 bytes (at most 256), the scoring
// as a u32 byte count and bytes, then the control groups (battle_view_hints.hpp). Version 3 has no control groups,
// version 2 no field of view either, version 1 no scoring either; all three still load. All integers are little-endian.

#include "battle_view_hints.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::viewer {

struct SkirmishSaveHints final {
    BattleSaveView view;
    std::string label; // shown in the save list; the map's name
    std::string scoring; // the viewer's results-screen scoring state
    friend bool operator==(const SkirmishSaveHints&, const SkirmishSaveHints&) = default;
};

inline constexpr std::array<std::uint8_t, 8> skirmish_save_hints_magic{'E', 'A', 'W', 'R', 'S', 'K', 'H', 4};
inline constexpr std::size_t skirmish_save_hints_label_limit = 256;

[[nodiscard]] inline std::vector<std::uint8_t> encode_skirmish_save_hints(const SkirmishSaveHints& hints) {
    std::vector<std::uint8_t> bytes(skirmish_save_hints_magic.begin(), skirmish_save_hints_magic.end());
    hint_bytes::put(bytes, hints.view.camera ? 1U : 0U);
    if (hints.view.camera) put_battle_camera(bytes, *hints.view.camera);
    const std::size_t size = std::min(hints.label.size(), skirmish_save_hints_label_limit);
    hint_bytes::put(bytes, static_cast<std::uint32_t>(size));
    bytes.insert(bytes.end(), hints.label.begin(), hints.label.begin() + static_cast<std::ptrdiff_t>(size));
    hint_bytes::put(bytes, static_cast<std::uint32_t>(hints.scoring.size()));
    bytes.insert(bytes.end(), hints.scoring.begin(), hints.scoring.end());
    put_battle_groups(bytes, hints.view.groups);
    return bytes;
}

[[nodiscard]] inline std::optional<SkirmishSaveHints> decode_skirmish_save_hints(const std::vector<std::uint8_t>& bytes) {
    std::size_t at = skirmish_save_hints_magic.size();
    if (bytes.size() < at) return std::nullopt;
    for (std::size_t index = 0; index + 1 < at; ++index) {
        if (bytes[index] != skirmish_save_hints_magic[index]) return std::nullopt;
    }
    const auto version = bytes[7];
    if (version < 1 || version > 4) return std::nullopt;
    const auto take_text = [&](std::string& text, const std::size_t limit) {
        std::uint32_t size{};
        if (!hint_bytes::take(bytes, at, size) || size > limit || bytes.size() - at < size) return false;
        text.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.begin() + static_cast<std::ptrdiff_t>(at + size));
        at += size;
        return true;
    };
    std::uint32_t flags{};
    if (!hint_bytes::take(bytes, at, flags) || (flags & ~1U) != 0U) return std::nullopt;
    SkirmishSaveHints hints;
    if ((flags & 1U) != 0U) {
        hints.view.camera = take_battle_camera(bytes, at, version >= 3);
        if (!hints.view.camera) return std::nullopt;
    }
    if (!take_text(hints.label, skirmish_save_hints_label_limit)) return std::nullopt;
    if (version >= 2 && !take_text(hints.scoring, bytes.size())) return std::nullopt;
    if (version >= 4 && !take_battle_groups(bytes, at, hints.view.groups)) return std::nullopt;
    if (at != bytes.size()) return std::nullopt;
    return hints;
}

} // namespace eawr::viewer
