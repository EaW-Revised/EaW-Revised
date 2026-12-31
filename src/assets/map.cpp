#include "eawr/core/load_profile.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/vfs/vfs.hpp"
#include "asset_internal.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/data/tag_trace.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace eawr::assets {
std::string describe_source_vec3(const SourceVec3& value) {
    return std::to_string(value.x) + ", " + std::to_string(value.y) + ", " + std::to_string(value.z);
}

std::uint32_t object_type_crc(const std::string_view logical_name) noexcept {
    return core::object_type_crc(logical_name);
}

ObjectTypeCatalog object_type_catalog(const data::Catalog& catalog) {
    // #628: a name index over every object, not objects the scene uses.
    const data::tag_trace::Unrecorded unrecorded;
    ObjectTypeCatalog result;
    for (const auto& definition : catalog.definitions()) {
        if (!definition.namespace_winner || definition.id.empty() || definition.category != data::Category::game_object) continue;
        ObjectTypeRef entry;
        entry.logical_name = definition.id;
        entry.source = definition.root.source;
        // The model chain is read as the resolved effective object has it, so an
        // inherited model is found.  A failed resolution leaves every tag
        // absent rather than substituting the definition's own partial view.
        // Four texts are read, not the object: a resolved copy of every object
        // stayed in the catalog's cache (190 to 220 MiB with a large mod).
        constexpr std::array<std::string_view, 4> tags{"Model_Name", "Land_Model_Name", "Space_Model_Name",
            "No_Reflection_Below_Detail_Level"};
        std::array<std::optional<std::string>, 4> texts;
        if (catalog.read_texts(definition.id, data::Category::game_object, tags, texts)) {
            for (auto& text : texts) if (text && text->empty()) text.reset();
            entry.model_name = std::move(texts[0]);
            entry.land_model_name = std::move(texts[1]);
            entry.space_model_name = std::move(texts[2]);
            if (const auto& detail = texts[3]) {
                const std::size_t first = detail->find_first_of("0123456789");
                const char* const end = detail->data() + detail->size();
                std::uint32_t level{};
                if (first != std::string::npos && std::from_chars(detail->data() + first, end, level).ec == std::errc{}) entry.mirrored_from_detail = level;
            }
        }
        result.entries.push_back(std::move(entry));
    }
    return result;
}

std::string_view to_string(const MapIssue issue) noexcept {
    switch (issue) {
    case MapIssue::unknown_root_field: return "unknown_root_field";
    case MapIssue::duplicate_root_field: return "duplicate_root_field";
    case MapIssue::unknown_chunk: return "unknown_chunk";
    case MapIssue::optional_section_absent: return "optional_section_absent";
    case MapIssue::preview_not_decoded: return "preview_not_decoded";
    case MapIssue::main_group_absent: return "main_group_absent";
    case MapIssue::kind_structure_mismatch: return "kind_structure_mismatch";
    case MapIssue::declared_extents_invalid: return "declared_extents_invalid";
    case MapIssue::environment_stream_invalid: return "environment_stream_invalid";
    case MapIssue::volume_stream_invalid: return "volume_stream_invalid";
    case MapIssue::terrain_absent: return "terrain_absent";
    case MapIssue::terrain_legacy_plane: return "terrain_legacy_plane";
    case MapIssue::terrain_header_invalid: return "terrain_header_invalid";
    case MapIssue::terrain_dimensions: return "terrain_dimensions";
    case MapIssue::terrain_cell_count: return "terrain_cell_count";
    case MapIssue::terrain_plane_size: return "terrain_plane_size";
    case MapIssue::terrain_material_stream_invalid: return "terrain_material_stream_invalid";
    case MapIssue::terrain_material_slot: return "terrain_material_slot";
    case MapIssue::passability_size: return "passability_size";
    case MapIssue::water_stream_invalid: return "water_stream_invalid";
    case MapIssue::water_texture_invalid: return "water_texture_invalid";
    case MapIssue::placement_record_shape: return "placement_record_shape";
    case MapIssue::placement_stream_invalid: return "placement_stream_invalid";
    case MapIssue::placement_crc_absent: return "placement_crc_absent";
    case MapIssue::placement_type_missing: return "placement_type_missing";
    case MapIssue::placement_type_collision: return "placement_type_collision";
    case MapIssue::orientation_absent: return "orientation_absent";
    case MapIssue::orientation_nonfinite: return "orientation_nonfinite";
    case MapIssue::orientation_three_axis: return "orientation_three_axis";
    case MapIssue::ai_zone_invalid: return "ai_zone_invalid";
    }
    return "unknown";
}

std::optional<std::array<std::uint32_t, 2>> ai_zone_centre_bits(const MapAiZone& zone) noexcept {
    if (!zone.position) return std::nullopt;
    return std::array<std::uint32_t, 2>{std::bit_cast<std::uint32_t>(zone.position->x), std::bit_cast<std::uint32_t>(zone.position->y)};
}

core::Result<Map> load_map(const vfs::Vfs& filesystem, const std::string_view path, const ObjectTypeCatalog& catalog) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::map);
    auto record = filesystem.stat(path); if (!record) return core::Result<Map>::failure(record.error());
    // Reject an oversize record from its stat size, before open() allocates.
    if (record.value().size > detail::max_file_size) {
        return core::Result<Map>::failure(detail::error(source_from(record.value()), diagnostic_codes::limit, "TED record exceeds 512 MiB safety limit before read"));
    }
    auto bytes = filesystem.open(path); if (!bytes) return core::Result<Map>::failure(bytes.error());
    return load_map(bytes.value(), source_from(record.value()), catalog);
}

} // namespace eawr::assets
