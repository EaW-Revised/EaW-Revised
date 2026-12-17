#pragma once

#include "eawr/assets/map.hpp"
#include "eawr/data/retail_values.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace eawr::assets {

// GPD-07: the map record identity is shared with the later land-entry consumer.
enum class UiMarkerKind { in_base, out_base, defender, specific, reinforcement, bunker, build_pad };
struct UiMapMarker {
    std::uint32_t record{};
    UiMarkerKind kind{};
    SourceVec3 position{};
    float x{}, y{};
    std::string specific_types;
    float map_width{}, map_height{};
};

// GPD-07: increasing squared distance from the mean of the header coordinates. Equal-distance entries keep header order.
inline void prioritize_in_base_markers(std::vector<UiMapMarker>& markers) {
    if (markers.empty()) return;
    double x = 0, y = 0;
    for (const auto& marker : markers) { x += marker.x; y += marker.y; }
    const auto n = static_cast<double>(markers.size()); x /= n; y /= n;
    const auto distance = [=](const UiMapMarker& marker) {
        const double dx = marker.x - x, dy = marker.y - y;
        return dx * dx + dy * dy;
    };
    std::stable_sort(markers.begin(), markers.end(), [&](const auto& a, const auto& b) { return distance(a) < distance(b); });
}

// GPD-06: one entry of the marker list the map file carries ahead of its body (root chunk 2): type name CRC and the
// position normalised by the map size.
struct UiMapHeaderEntry {
    std::uint32_t type_crc{};
    float x{}, y{};
};
[[nodiscard]] inline std::vector<UiMapHeaderEntry> ui_map_header(const Map& map) {
    std::vector<UiMapHeaderEntry> result;
    for (const auto& list : map.chunks) {
        if (list.id != 2) continue;
        for (const auto& record : list.children) {
            if (record.id != 0xB) continue;
            UiMapHeaderEntry entry;
            unsigned seen = 0;
            const auto& bytes = record.payload;
            for (std::size_t at = 0; at + 2 <= bytes.size();) {
                const auto id = std::to_integer<unsigned>(bytes[at]);
                const auto size = std::to_integer<std::size_t>(bytes[at + 1]);
                at += 2;
                if (size > bytes.size() - at) break;
                std::uint32_t word = 0;
                if (size == 4) for (std::size_t i = 0; i < 4; ++i) word |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8 * i);
                if (size == 4 && id == 0xD) { entry.type_crc = word; seen |= 1; }
                if (size == 4 && id == 0xE) { std::memcpy(&entry.x, &word, 4); seen |= 2; }
                if (size == 4 && id == 0xF) { std::memcpy(&entry.y, &word, 4); seen |= 4; }
                at += size;
            }
            if (seen == 7) result.push_back(entry);
        }
    }
    return result;
}

// Deterministic parse-work receipt for performance tests; includes nested chunks.
[[nodiscard]] inline std::size_t ui_map_chunk_count(const Map& map) {
    const auto count = [](const auto& self, const std::vector<RawChunk>& chunks) -> std::size_t {
        std::size_t total = chunks.size();
        for (const auto& chunk : chunks) total += self(self, chunk.children);
        return total;
    };
    return count(count, map.chunks);
}

// GPD-05..10: the table is the map's header list, in its order; which types are in it was decided when the map was saved.
// Each entry takes the record identity of the nearest unused placement of its type. A position is measured from the map's
// corner, so the normalised coordinate is position over size. Invalid map dimensions or positions do not produce guesses.
// A position outside [0, declared size] on either axis has no place in the window: it is skipped and counted in `notes`
// (one line), never clamped and never an error. So is an entry without a placement.
[[nodiscard]] inline std::vector<UiMapMarker> ui_map_markers(const Map& map, const data::Catalog& catalog,
    std::vector<std::string>* notes = nullptr) {
    std::size_t refused = 0, unmatched = 0;
    std::vector<UiMapMarker> inside, outside, defenders, specific, reinforcements, bunkers, pads;
    if (!map.declared_extents || !(map.declared_extents->first > 0) || !(map.declared_extents->second > 0)) return {};
    const auto width = map.declared_extents->first, height = map.declared_extents->second;
    struct Candidate { std::uint32_t type_crc{}; const Placement* placement{}; bool used{}; };
    std::vector<Candidate> candidates;
    for (const auto& placement : map.placements) {
        if (!placement.position || placement.type_resolution != TypeResolution::unique || placement.type_candidates.size() != 1) continue;
        const auto& pos = *placement.position;
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) continue;
        candidates.push_back({object_type_crc(placement.type_candidates.front().logical_name), &placement, false});
    }
    for (const auto& entry : ui_map_header(map)) {
        if (!std::isfinite(entry.x) || !std::isfinite(entry.y) || entry.x < 0 || entry.y < 0 || entry.x > 1 || entry.y > 1) {
            ++refused;
            continue;
        }
        Candidate* match = nullptr;
        double nearest = 0;
        for (auto& candidate : candidates) {
            if (candidate.used || candidate.type_crc != entry.type_crc) continue;
            const double dx = candidate.placement->position->x / width - entry.x;
            const double dy = candidate.placement->position->y / height - entry.y;
            const double distance = dx * dx + dy * dy;
            if (!match || distance < nearest) { match = &candidate; nearest = distance; }
        }
        if (!match) { ++unmatched; continue; }
        match->used = true;
        const auto& placement = *match->placement;
        const auto& type = placement.type_candidates.front().logical_name;
        const auto resolved = catalog.resolve(type, data::Category::game_object);
        if (!resolved) continue;
        std::string name = type;
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const auto targets = resolved.value().single_text("Marker_For_Specific_Object_Type");
        UiMarkerKind kind;
        if (name == "IN BASE SPECIAL STRUCTURE POSITION") kind = UiMarkerKind::in_base;
        else if (name == "OUT BASE SPECIAL STRUCTURE POSITION") kind = UiMarkerKind::out_base;
        else if (name == "DEFENDING FORCES POSITION") kind = UiMarkerKind::defender;
        else if (!targets.empty()) kind = UiMarkerKind::specific;
        else if (name.starts_with("REINFORCEMENT_POINT")) kind = UiMarkerKind::reinforcement;
        else if (name == "GARRISON_BUNKER_CAPTURABLE") kind = UiMarkerKind::bunker;
        else if (name == "SKIRMISH_BUILD_PAD") kind = UiMarkerKind::build_pad;
        else continue;
        UiMapMarker marker{placement.key.record_ordinal, kind, *placement.position, entry.x, entry.y, targets, width, height};
        switch (kind) {
        case UiMarkerKind::in_base: inside.push_back(marker); break;
        case UiMarkerKind::out_base: outside.push_back(marker); break;
        case UiMarkerKind::defender: defenders.push_back(marker); break;
        case UiMarkerKind::specific: specific.push_back(marker); break;
        case UiMarkerKind::reinforcement: reinforcements.push_back(marker); break;
        case UiMarkerKind::bunker: bunkers.push_back(marker); break;
        case UiMarkerKind::build_pad: pads.push_back(marker); break;
        }
    }
    if (notes && refused)
        notes->push_back(std::to_string(refused) + " map marker position(s) lie outside the declared map size and were skipped");
    if (notes && unmatched)
        notes->push_back(std::to_string(unmatched) + " map marker list entries have no placed object and were skipped");
    prioritize_in_base_markers(inside);
    std::vector<UiMapMarker> result;
    const auto append = [&](const auto& source, const std::size_t cap) {
        for (const auto& marker : source) { if (result.size() >= cap) break; result.push_back(marker); }
    };
    append(inside, 80); append(specific, 80); append(outside, 80);
    const auto unit_cap = result.size() + 10; append(defenders, unit_cap);
    result.insert(result.end(), reinforcements.begin(), reinforcements.end());
    result.insert(result.end(), bunkers.begin(), bunkers.end());
    result.insert(result.end(), pads.begin(), pads.end());
    return result;
}
} // namespace eawr::assets
