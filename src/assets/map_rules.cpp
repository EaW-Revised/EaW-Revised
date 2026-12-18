#include "map_rules.hpp"

#include "eawr/core/text.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

namespace eawr::assets {
namespace {

constexpr std::byte neutral_faction{3}; // its place in FoC's faction list, by which a map names an owner
constexpr std::uint32_t owner_field = 2;

// GDR-20: on these maps no player owns the objects of this type at the start.
struct NeutralObjects {
    std::string_view map;
    std::string_view type;
};
constexpr std::array neutral_objects{
    NeutralObjects{"data/art/maps/_space_planet_felucia_01.ted", "Defense_Satellite_Laser_Pad"},
    NeutralObjects{"data/art/maps/_space_planet_muunilinst_01.ted", "Defense_Satellite_Laser_Pad"},
    NeutralObjects{"data/art/maps/_mp_space_bothawui.ted", "Skirmish_Hutt_Asteroid_Base"},
    NeutralObjects{"data/art/maps/_mp_land_hoth.ted", "Skirmish_Outpost_Pad"},
    NeutralObjects{"data/art/maps/_mp_land_mandalore.ted", "Secondary_Abandoned_Sensor"},
};
// GDR-21: a multiplayer space map has no ships of its own.
constexpr std::string_view map_without_ships = "data/art/maps/_mp_space_kamino.ted";
constexpr std::string_view backdrop = "Kamino_Backdrop_Large";

bool is(const Placement& placement, const std::string_view type) {
    return placement.type_candidates.size() == 1 && core::iequals(placement.type_candidates.front().logical_name, type);
}

bool make_neutral(Placement& placement) {
    bool changed = false;
    for (auto& field : placement.fields) {
        if (field.id != owner_field || field.bytes.size() != 4 || field.bytes.front() != std::byte{0}) continue;
        field.bytes.front() = neutral_faction;
        changed = true;
    }
    return changed;
}

bool squadron(const Placement& placement) {
    return placement.type_candidates.size() == 1
        && core::to_lower(placement.type_candidates.front().logical_name).ends_with("_squadron");
}

} // namespace

void apply_map_rules(Map& map) {
    if (map.source.origin != vfs::AssetOrigin::archive || map.source.layer_id != "expansion") return;
    bool changed = false;
    for (const auto& rule : neutral_objects) {
        if (rule.map != map.source.logical_path) continue;
        for (auto& placement : map.placements)
            if (is(placement, rule.type) && make_neutral(placement)) changed = true;
    }
    const bool without_ships = map.source.logical_path == map_without_ships;
    if (without_ships && std::erase_if(map.placements, squadron) != 0) changed = true;
    if (!changed) return;
    // GDR-22: a battle creates a map's objects in this order.
    std::reverse(map.placements.begin(), map.placements.end());
    if (without_ships)
        std::stable_partition(map.placements.begin(), map.placements.end(),
            [](const Placement& placement) { return is(placement, backdrop); });
    std::map<std::uint32_t, std::uint32_t> ordinals; // before, now
    for (std::uint32_t now = 0; now < map.placements.size(); ++now)
        ordinals.emplace(std::exchange(map.placements[now].key.record_ordinal, now), now);
    for (auto& issue : map.issues) {
        if (!issue.record_ordinal) continue;
        const auto moved = ordinals.find(*issue.record_ordinal);
        issue.record_ordinal = moved == ordinals.end() ? std::nullopt : std::optional(moved->second);
    }
}

} // namespace eawr::assets
