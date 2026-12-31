#pragma once

#include "map_input.hpp"
#include "eawr/sim/galactic/hero_return.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::viewer::galactic {

struct HeroMapEntry {
    sim::galactic::TypeId type{};
    ObjectId actor{}, planet{};
    std::int64_t rank{25};
    bool scheduled{};
    std::uint64_t start_frame{}, deadline{};
    double completion{1.0};
    friend bool operator==(const HeroMapEntry&, const HeroMapEntry&) = default;
};

// Retail CRC-32 of the upper-cased type name (same function as assets::object_type_crc; kept local so this
// engine-free header and its test need no assets library).
[[nodiscard]] constexpr std::uint32_t hero_name_crc(std::string_view name) noexcept {
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char raw : name) {
        crc ^= static_cast<std::uint32_t>(raw >= 'a' && raw <= 'z' ? raw - ('a' - 'A') : raw);
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1U) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
    return ~crc;
}

// WGUI-89: live locally owned named heroes with icons and parents, once per type.
// Debug-build evidence indicates retail sorts the slot list ascending by authored rank, equal
// ranks by ascending type-name CRC, and fills the authored hero slots in that order (slot 0 first, the one at the
// frame's top right). The returned vector is that whole slot list, never cut: the hero strip places the first heroes
// on the frame's authored slots and the rest in rows below them. The earlier cut to six was the retail clamp of the
// frame art variant, not of the slot list (the headless walk of the strip's update shows the slot loop running to the
// last authored slot). Retail leaves ranks below 1 unordered against other
// ranks; we place them after all positive ranks (CRC order) so the sort is a strict weak ordering.
// Scheduled rows come only from copied local owner publications.
template<class Art>
[[nodiscard]] std::vector<HeroMapEntry> collect_map_heroes(
    const sim::galactic::GalacticSnapshot& snapshot, PlayerId local,
    const std::map<sim::galactic::TypeId, std::string>& names, const Art& art,
    std::span<const sim::galactic::HeroReturnView> returns = {}) {
    const auto hero = [&](sim::galactic::TypeId type, bool named_only) {
        const auto name = names.find(type);
        if (name == names.end()) return false;
        const auto row = art.find(name->second);
        return row != art.end() && (named_only ? row->second.named_hero : row->second.hero);
    };
    std::map<sim::galactic::TypeId, HeroMapEntry> unique;
    const auto actors = snapshot.actor_records();
    for (const auto& actor : actors) {
        if (!local || actor.owner != local || actor.dead || actor.delete_pending || !actor.container
            || !hero(actor.current_type, true)) continue;
        const auto& look = art.at(names.at(actor.current_type));
        if (look.icon.empty()) continue;
        const auto parent = std::lower_bound(actors.begin(), actors.end(), actor.container,
            [](const auto& row, auto id) { return row.id < id; });
        if (parent != actors.end() && parent->id == actor.container && hero(parent->current_type, false)) continue;
        const auto location = actor_location(snapshot, actor.id);
        if (!location.planet && location.transit_owner != local) continue;
        // WGUI-89-T: retain the first parked representative when a type also travels.
        const HeroMapEntry entry{actor.current_type, actor.id, location.planet, look.hero_rank};
        const auto [it, inserted] = unique.try_emplace(actor.current_type, entry);
        if (!inserted && !it->second.planet && location.planet) it->second = entry;
    }
    for (const auto& row : returns) {
        if (!local || row.owner != local || !hero(row.type, true) || row.start_frame > row.deadline) continue;
        const auto& look = art.at(names.at(row.type));
        if (look.icon.empty()) continue;
        const auto frame = snapshot.clock().galactic_frame;
        double completion{};
        // WGUI-89: no wall time or inferred delay. Overdue retained placements reset to zero.
        if (frame >= row.start_frame && frame <= row.deadline) {
            completion = row.deadline == row.start_frame ? 1.0
                : static_cast<double>(frame - row.start_frame) / static_cast<double>(row.deadline - row.start_frame);
        }
        unique.try_emplace(row.type, HeroMapEntry{row.type, 0, row.planet, look.hero_rank,
            true, row.start_frame, row.deadline, completion});
    }
    std::vector<HeroMapEntry> result;
    for (const auto& [type, entry] : unique) {
        static_cast<void>(type);
        result.push_back(entry);
    }
    const auto crc = [&](const HeroMapEntry& entry) { return hero_name_crc(names.at(entry.type)); };
    std::sort(result.begin(), result.end(), [&](const HeroMapEntry& left, const HeroMapEntry& right) {
        if (left.rank != right.rank) {
            const bool left_ranked = left.rank > 0, right_ranked = right.rank > 0;
            if (left_ranked != right_ranked) return left_ranked;
            if (left_ranked) return left.rank < right.rank;
        }
        const auto left_crc = crc(left), right_crc = crc(right);
        return left_crc != right_crc ? left_crc < right_crc : left.type < right.type;
    });
    return result;
}

} // namespace eawr::viewer::galactic
