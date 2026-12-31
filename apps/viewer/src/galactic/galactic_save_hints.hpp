#pragma once

#include "../battle_view_hints.hpp"
#include "battle_dialog_model.hpp"
#include "story_gui_properties.hpp"
#include "eawr/sim/galactic/types.hpp"
#include "eawr/sim/seat.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {
// The running battle as one seat saw it when the campaign was saved (BVS-01..BVS-04). Another seat that loads the file, or
// another battle, never takes it.
struct SavedBattleView {
    std::uint64_t conflict{};
    sim::SeatId seat{};
    BattleSaveView view{};
    friend bool operator==(const SavedBattleView&, const SavedBattleView&) = default;
};
struct SavedBuildTab {
    sim::SeatId seat{};
    bool space{};
    [[nodiscard]] bool space_for(sim::SeatId local) const noexcept { return local == seat && space; }
    friend bool operator==(const SavedBuildTab&, const SavedBuildTab&) = default;
};
// "EAWRUIS" and a version byte. Version 6 adds a u8 that says whether a battle view follows: conflict u64, seat u32,
// u8 camera present, the camera block, the control groups (battle_view_hints.hpp). Version 7 ends with the script-set state
// of the dialog shells (SGC-19, story_gui_properties.hpp). Version 8 inserts the saving seat and tab before that state.
struct ViewHints {
    BattleSummaryAcknowledgements acknowledgement;
    std::uint64_t selected{}, briefing{};
    bool briefing_done{};
    std::map<std::uint64_t, std::int64_t> fleet_indices{};
    std::vector<std::uint8_t> automatic_summary{};
    StoryGuiState story_gui{};
    std::optional<SavedBattleView> battle{};
    SavedBuildTab build_tab{};
    friend bool operator==(const ViewHints&, const ViewHints&) = default;
};
inline std::vector<std::uint8_t> view_hints(ViewHints hints) {
    std::vector<std::uint8_t> bytes{'E', 'A', 'W', 'R', 'U', 'I', 'S', 8};
    for (const auto value : {hints.acknowledgement.returned, hints.acknowledgement.automatic, hints.selected, hints.briefing})
        for (unsigned b = 0; b < 8; ++b) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * b)));
    bytes.push_back(hints.briefing_done ? 1 : 0);
    const auto count = static_cast<std::uint32_t>(hints.fleet_indices.size());
    for (unsigned b = 0; b < 4; ++b) bytes.push_back(static_cast<std::uint8_t>(count >> (8U * b)));
    for (const auto& [id, index] : hints.fleet_indices) {
        for (const auto value : {id, static_cast<std::uint64_t>(index)})
            for (unsigned b = 0; b < 8; ++b) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * b)));
    }
    const auto size = static_cast<std::uint32_t>(hints.automatic_summary.size());
    for (unsigned b = 0; b < 4; ++b) bytes.push_back(static_cast<std::uint8_t>(size >> (8U * b)));
    bytes.insert(bytes.end(), hints.automatic_summary.begin(), hints.automatic_summary.end());
    bytes.push_back(hints.battle ? 1 : 0);
    if (hints.battle) {
        hint_bytes::put(bytes, hints.battle->conflict);
        hint_bytes::put(bytes, hints.battle->seat.value);
        bytes.push_back(hints.battle->view.camera ? 1 : 0);
        if (hints.battle->view.camera) put_battle_camera(bytes, *hints.battle->view.camera);
        put_battle_groups(bytes, hints.battle->view.groups);
    }
    hint_bytes::put(bytes, hints.build_tab.seat.value);
    bytes.push_back(hints.build_tab.space ? 1 : 0);
    encode_story_gui(bytes, hints.story_gui);
    return bytes;
}
inline ViewHints view_hints(const std::vector<std::uint8_t>& bytes) {
    constexpr std::size_t fixed = 49; // magic, five fields, two empty counts
    const auto header = view_hints(ViewHints{});
    if (bytes.size() < fixed || !std::equal(header.begin(), header.begin() + 7, bytes.begin()) || bytes[40] > 1) return {};
    const auto version = bytes[7];
    if (version < 5 || version > header[7]) return {};
    ViewHints values;
    for (unsigned b = 0; b < 8; ++b) {
        values.acknowledgement.returned |= static_cast<std::uint64_t>(bytes[8 + b]) << (8U * b);
        values.acknowledgement.automatic |= static_cast<std::uint64_t>(bytes[16 + b]) << (8U * b);
        values.selected |= static_cast<std::uint64_t>(bytes[24 + b]) << (8U * b);
        values.briefing |= static_cast<std::uint64_t>(bytes[32 + b]) << (8U * b);
    }
    values.briefing_done = bytes[40] != 0;
    std::uint32_t count{};
    for (unsigned b = 0; b < 4; ++b) count |= static_cast<std::uint32_t>(bytes[41 + b]) << (8U * b);
    if (count > sim::galactic::galactic_max_objects || count > (bytes.size() - fixed) / 16) return {};
    std::uint64_t previous{};
    for (std::uint32_t row = 0; row < count; ++row) {
        std::uint64_t id{}, index{};
        const auto at = std::size_t{45} + static_cast<std::size_t>(row) * 16;
        for (unsigned b = 0; b < 8; ++b) {
            id |= static_cast<std::uint64_t>(bytes[at + b]) << (8U * b);
            index |= static_cast<std::uint64_t>(bytes[at + 8 + b]) << (8U * b);
        }
        if (id <= previous || index > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return {};
        values.fleet_indices.emplace(id, static_cast<std::int64_t>(index)); previous = id;
    }
    auto at = std::size_t{45} + static_cast<std::size_t>(count) * 16;
    std::uint32_t size{};
    for (unsigned b = 0; b < 4; ++b) size |= static_cast<std::uint32_t>(bytes[at + b]) << (8U * b);
    at += 4;
    if (size > bytes.size() - at) return {};
    values.automatic_summary.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.begin() + static_cast<std::ptrdiff_t>(at + size));
    at += size;
    if (version >= 6) {
        std::uint8_t present{}, camera{};
        if (!hint_bytes::take(bytes, at, present) || present > 1) return {};
        if (present != 0) {
            auto& battle = values.battle.emplace();
            if (!hint_bytes::take(bytes, at, battle.conflict) || !hint_bytes::take(bytes, at, battle.seat.value)
                || !hint_bytes::take(bytes, at, camera) || camera > 1) return {};
            if (camera != 0 && !(battle.view.camera = take_battle_camera(bytes, at))) return {};
            if (!take_battle_groups(bytes, at, battle.view.groups)) return {};
        }
    }
    if (version >= 8) {
        std::uint8_t space{};
        if (!hint_bytes::take(bytes, at, values.build_tab.seat.value)
            || !hint_bytes::take(bytes, at, space) || space > 1) return {};
        values.build_tab.space = space != 0;
    }
    if (version >= 7) {
        auto story_gui = decode_story_gui(bytes, at); // it ends the payload
        if (!story_gui) return {};
        values.story_gui = std::move(*story_gui);
    } else if (at != bytes.size()) return {};
    return values;
}
// The view a battle that is being shown starts with. It is used up by the first battle shown after the load, also when that
// is another battle or another seat's screen, so a later battle never inherits it.
[[nodiscard]] inline BattleSaveView take_saved_battle_view(std::optional<SavedBattleView>& held, const std::uint64_t conflict,
                                                           const sim::SeatId seat) {
    const auto saved = std::exchange(held, std::nullopt);
    return saved && saved->conflict == conflict && saved->seat == seat ? saved->view : BattleSaveView{};
}
} // namespace eawr::viewer::galactic
