#include "eawr/presentation/terrain/terrain.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace eawr::presentation::terrain {
namespace {

core::Diagnostic diagnostic(
    const assets::Source& source, const std::string_view code, std::string message) {
    return core::Diagnostic{
        .code = std::string(code),
        .severity = core::Severity::error,
        .message = std::move(message),
        .logical_path = source.logical_path.empty()
            ? std::nullopt : std::optional(source.logical_path),
        .line = std::nullopt,
        .column = std::nullopt,
        .source_id = source.source_id.empty()
            ? std::nullopt : std::optional(source.source_id),
    };
}

template <typename T>
core::Result<T> fail(
    const assets::Source& source, const std::string_view code, std::string message) {
    return core::Result<T>::failure(diagnostic(source, code, std::move(message)));
}

// Source height of a clamped grid sample.  Clamping at the border keeps the
// central difference defined without inventing a sample outside the map.
double source_height(
    const assets::Terrain& source, const std::int64_t column, const std::int64_t row) {
    const auto clamp = [](const std::int64_t value, const std::uint32_t extent) {
        const auto limit = static_cast<std::int64_t>(extent) - 1;
        return value < 0 ? std::int64_t{0} : (value > limit ? limit : value);
    };
    const std::int64_t x = clamp(column, source.width);
    const std::int64_t y = clamp(row, source.height);
    const auto index = static_cast<std::size_t>(y) * source.width + static_cast<std::size_t>(x);
    return static_cast<double>(source.samples[index].height_sample) * source.height_scale;
}

// Central differences over the source heightfield.  The surface is
// z = f(x, y) in source space, so its normal is (-dz/dx, -dz/dy, 1) before the
// one basis conversion.
assets::Vec3f source_normal(
    const assets::Terrain& source, const std::uint32_t column, const std::uint32_t row) {
    const auto x = static_cast<std::int64_t>(column);
    const auto y = static_cast<std::int64_t>(row);
    const double span = 2.0 * source.cell_spacing;
    const double slope_x = (source_height(source, x + 1, y) - source_height(source, x - 1, y)) / span;
    const double slope_y = (source_height(source, x, y + 1) - source_height(source, x, y - 1)) / span;
    const double length = std::hypot(slope_x, slope_y, 1.0);
    return {static_cast<float>(-slope_x / length),
            static_cast<float>(-slope_y / length),
            static_cast<float>(1.0 / length)};
}

void expand(assets::Vec3f& minimum, assets::Vec3f& maximum, const assets::Vec3f point) {
    minimum.x = std::min(minimum.x, point.x);
    minimum.y = std::min(minimum.y, point.y);
    minimum.z = std::min(minimum.z, point.z);
    maximum.x = std::max(maximum.x, point.x);
    maximum.y = std::max(maximum.y, point.y);
    maximum.z = std::max(maximum.z, point.z);
}

constexpr assets::Vec3f lowest_bound{
    std::numeric_limits<float>::max(),
    std::numeric_limits<float>::max(),
    std::numeric_limits<float>::max(),
};
constexpr assets::Vec3f highest_bound{
    std::numeric_limits<float>::lowest(),
    std::numeric_limits<float>::lowest(),
    std::numeric_limits<float>::lowest(),
};

} // namespace

bool declared(const std::optional<std::string>& name) {
    if (!name) return false;
    for (const unsigned char character : *name) {
        if (character > ' ') return true;
    }
    return false;
}

std::vector<bool> hole_slots(const assets::Terrain& ground) {
    std::vector<bool> result(std::max<std::size_t>(ground.materials.size(), 256));
    for (std::size_t slot = 0; slot < ground.materials.size(); ++slot) {
        for (const assets::RawField& field : ground.materials[slot].fields) {
            if (field.id == 0x23 && !field.bytes.empty()) result[slot] = field.bytes[0] != std::byte{0};
        }
    }
    // A map without any solid ground point would have no ground at all: it keeps its ground.
    const bool solid = std::any_of(ground.samples.begin(), ground.samples.end(),
        [&](const assets::TerrainSample& sample) { return !result[sample.material_slot]; });
    if (!solid) result.assign(result.size(), false);
    return result;
}

bool has_holes(const assets::Terrain& ground) {
    const std::vector<bool> holes = hole_slots(ground);
    return std::any_of(ground.samples.begin(), ground.samples.end(),
        [&](const assets::TerrainSample& sample) { return holes[sample.material_slot]; });
}

namespace {

assets::Vertex grid_vertex(
    const assets::Terrain& source, const std::uint32_t column, const std::uint32_t row) {
    const auto index = static_cast<std::size_t>(row) * source.width + column;
    const assets::TerrainSample& sample = source.samples[index];
    const assets::Vec3f position{
        static_cast<float>(static_cast<double>(column) * source.cell_spacing),
        static_cast<float>(static_cast<double>(row) * source.cell_spacing),
        static_cast<float>(static_cast<double>(sample.height_sample) * source.height_scale),
    };
    // `vertex_intensity` is retained as a monochrome vertex term.  The TED
    // contract names it an intensity and explicitly not a blend weight, but its
    // exact role is unproven, so it is carried losslessly rather than folded
    // into geometry or a material constant here.
    const float intensity = static_cast<float>(sample.vertex_intensity) / 255.0F;
    assets::Vertex vertex;
    // Source basis, like every other `assets::Model`.  The renderer applies the
    // one documented conversion when it uploads.
    vertex.position = position;
    vertex.normal = source_normal(source, column, row);
    // One texture tile per cell.  The authored tile rate is not derivable from
    // the fields this loader retains, so it is stated here rather than implied.
    vertex.texcoord[0] = {static_cast<float>(column), static_cast<float>(row)};
    vertex.color = {intensity, intensity, intensity, 1.0F};
    return vertex;
}

SurfaceEffect select_effect(const assets::TerrainMaterial& material) {
    if (!declared(material.primary_texture)) return SurfaceEffect::undeclared;
    if (declared(material.secondary_texture)) return SurfaceEffect::terrain_render_bump_dual;
    return SurfaceEffect::terrain_render_bump_nobump;
}

} // namespace

core::Result<Mesh> build(const assets::Map& map, const BuildOptions& options) {
    if (options.chunk_cells == 0 || options.chunk_cells > max_chunk_cells) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_options,
            "terrain chunk size must be between 1 and 128 cells");
    }
    if (!map.terrain) {
        return fail<Mesh>(map.source, diagnostic_codes::no_terrain,
            "map has no semantic terrain view; a space or raw-only map is not an empty heightfield");
    }
    const assets::Terrain& source = *map.terrain;
    if (source.width < 2 || source.height < 2) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain grid needs at least two samples on each axis to form a cell");
    }
    const auto size_limit = std::numeric_limits<std::size_t>::max();
    if (source.width > size_limit / source.height) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain grid sample count exceeds the supported size");
    }
    const auto expected = static_cast<std::size_t>(source.width) * source.height;
    if (source.samples.size() != expected) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain sample count disagrees with the declared grid");
    }
    if (!std::isfinite(source.cell_spacing) || source.cell_spacing <= 0.0F) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain cell spacing must be finite and positive");
    }
    if (!std::isfinite(source.height_scale)) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain height scale must be finite");
    }
    const std::uint32_t cells_x = source.width - 1;
    const std::uint32_t cells_y = source.height - 1;
    const double float_limit = std::numeric_limits<float>::max();
    if (static_cast<double>(cells_x) * source.cell_spacing > float_limit
        || static_cast<double>(cells_y) * source.cell_spacing > float_limit) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain grid extent exceeds the finite position range");
    }
    if (source.materials.size() > 256) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain material descriptor count exceeds the 8-bit slot range");
    }
    const auto cell_count = static_cast<std::uint64_t>(cells_x) * cells_y;
    if (cell_count > std::numeric_limits<std::uint64_t>::max() / 4) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain geometry count exceeds the supported size");
    }
    const auto chunks_x = cells_x / options.chunk_cells + (cells_x % options.chunk_cells != 0);
    const auto chunks_y = cells_y / options.chunk_cells + (cells_y % options.chunk_cells != 0);
    if (chunks_x > size_limit / chunks_y) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain chunk count exceeds the supported size");
    }
    for (std::uint32_t row = 0; row < source.height; ++row) {
        for (std::uint32_t column = 0; column < source.width; ++column) {
            const auto index = static_cast<std::size_t>(row) * source.width + column;
            const auto& sample = source.samples[index];
            if (std::abs(static_cast<double>(sample.height_sample) * source.height_scale)
                > float_limit) {
                return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
                    "terrain sample height exceeds the finite position range");
            }
            if (!source.materials.empty() && column < cells_x && row < cells_y
                && sample.material_slot >= source.materials.size()) {
                return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
                    "terrain sample names a material slot outside the descriptor list");
            }
        }
    }

    Mesh mesh;
    mesh.source = map.source;
    mesh.chunk_cells = options.chunk_cells;
    mesh.grid_width = source.width;
    mesh.grid_height = source.height;
    mesh.cell_spacing = source.cell_spacing;
    mesh.height_scale = source.height_scale;
    mesh.bounds_min = lowest_bound;
    mesh.bounds_max = highest_bound;
    mesh.notices = map.notices;

    if (source.materials.empty()) {
        mesh.notices.push_back({0, 0, 0,
            "terrain declares no material descriptors; geometry is built untextured"});
    }
    mesh.slots.reserve(source.materials.size());
    for (std::size_t index = 0; index < source.materials.size(); ++index) {
        const assets::TerrainMaterial& material = source.materials[index];
        MaterialSlot slot;
        slot.slot = static_cast<std::uint8_t>(index);
        slot.effect = select_effect(material);
        slot.primary_texture = material.primary_texture;
        slot.secondary_texture = material.secondary_texture;
        mesh.slots.push_back(std::move(slot));
    }

    const std::vector<bool> holes = hole_slots(source);
    // Cells, not samples: the last row and column of samples close the final
    // cell and start no new one.
    mesh.chunks_x = chunks_x;
    mesh.chunks_y = chunks_y;
    mesh.chunks.reserve(static_cast<std::size_t>(mesh.chunks_x) * mesh.chunks_y);

    for (std::uint32_t chunk_y = 0; chunk_y < mesh.chunks_y; ++chunk_y) {
        for (std::uint32_t chunk_x = 0; chunk_x < mesh.chunks_x; ++chunk_x) {
            Chunk chunk;
            chunk.chunk_x = chunk_x;
            chunk.chunk_y = chunk_y;
            chunk.cell_origin_x = chunk_x * options.chunk_cells;
            chunk.cell_origin_y = chunk_y * options.chunk_cells;
            chunk.cells_x = std::min(options.chunk_cells, cells_x - chunk.cell_origin_x);
            chunk.cells_y = std::min(options.chunk_cells, cells_y - chunk.cell_origin_y);
            chunk.bounds_min = lowest_bound;
            chunk.bounds_max = highest_bound;

            // One surface per material slot present in this chunk, keyed by
            // slot so the output order is the slot order and not the order the
            // cells happened to be visited in.
            std::vector<Surface> by_slot(source.materials.empty() ? 1U : source.materials.size());
            for (std::size_t index = 0; index < by_slot.size(); ++index) {
                by_slot[index].material_slot = static_cast<std::uint8_t>(index);
            }

            for (std::uint32_t row = 0; row < chunk.cells_y; ++row) {
                for (std::uint32_t column = 0; column < chunk.cells_x; ++column) {
                    const std::uint32_t x = chunk.cell_origin_x + column;
                    const std::uint32_t y = chunk.cell_origin_y + row;
                    const auto anchor = static_cast<std::size_t>(y) * source.width + x;
                    // The cell takes the slot of its anchor sample.  Averaging
                    // or blending four slots would be a guess at the blend-map
                    // semantics this slice does not have.
                    // A map with no material descriptors declares no slots
                    // at all, so its samples cannot name one; the geometry is
                    // still built, untextured, under a single noticed surface.
                    std::uint8_t slot = source.materials.empty()
                        ? std::uint8_t{0} : source.samples[anchor].material_slot;
                    const std::array<assets::Vertex, 4> corners{
                        grid_vertex(source, x, y),
                        grid_vertex(source, x + 1, y),
                        grid_vertex(source, x + 1, y + 1),
                        grid_vertex(source, x, y + 1),
                    };
                    // The map keeps its size where the ground has holes: cameras and overviews frame it by these bounds.
                    for (const assets::Vertex& corner : corners) expand(mesh.bounds_min, mesh.bounds_max, corner.position);
                    if (holes[slot]) {
                        // LWD-24: a cell with a solid corner is drawn, by the lowest solid slot of its corners.
                        std::optional<std::uint8_t> solid;
                        for (const std::size_t index : {anchor + 1, anchor + source.width, anchor + source.width + 1}) {
                            const std::uint8_t other = source.samples[index].material_slot;
                            if (!holes[other]) solid = std::min(solid.value_or(other), other);
                        }
                        if (!solid) continue;
                        slot = *solid;
                    }
                    // The last row and column of samples are corners only, so their slot was not checked above.
                    if (slot >= by_slot.size()) continue;
                    Surface& surface = by_slot[slot];
                    if (surface.vertices.size() + 4
                        > static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max())) {
                        return fail<Mesh>(map.source, diagnostic_codes::invalid_options,
                            "chunk surface exceeds the 16-bit index bound; use a smaller chunk size");
                    }
                    const auto base = static_cast<std::uint16_t>(surface.vertices.size());
                    for (const assets::Vertex& corner : corners) {
                        expand(chunk.bounds_min, chunk.bounds_max, corner.position);
                        surface.vertices.push_back(corner);
                    }
                    // Counter-clockwise about the source up axis (+Z).  The
                    // asset-to-render rotation is proper, so this is still
                    // counter-clockwise about render up after upload.
                    const std::array<std::uint16_t, 6> order{0, 1, 2, 0, 2, 3};
                    for (const std::uint16_t offset : order) {
                        surface.indices.push_back(static_cast<std::uint16_t>(base + offset));
                    }
                }
            }

            for (Surface& surface : by_slot) {
                if (surface.indices.empty()) continue;
                if (surface.material_slot < mesh.slots.size()) {
                    mesh.slots[surface.material_slot].cells += surface.indices.size() / 6;
                }
                mesh.vertex_count += surface.vertices.size();
                mesh.triangle_count += surface.indices.size() / 3;
                chunk.surfaces.push_back(std::move(surface));
            }
            if (!chunk.surfaces.empty()) mesh.chunks.push_back(std::move(chunk));
        }
    }
    if (mesh.chunks.empty()) {
        return fail<Mesh>(map.source, diagnostic_codes::invalid_terrain,
            "terrain produced no drawable chunk");
    }
    return core::Result<Mesh>::success(std::move(mesh));
}

namespace {

assets::Submesh build_submesh(const Mesh& mesh, const Surface& surface) {
    assets::Submesh submesh;
    submesh.vertices = surface.vertices;
    submesh.indices = surface.indices;
    if (surface.material_slot < mesh.slots.size()) {
        const MaterialSlot& slot = mesh.slots[surface.material_slot];
        submesh.shader = std::string(effect_program(slot.effect));
        if (slot.primary_texture) {
            submesh.parameters.push_back(
                {"DiffuseTexture0", assets::ParameterKind::texture, *slot.primary_texture});
        }
        if (slot.secondary_texture) {
            submesh.parameters.push_back(
                {"DiffuseTexture1", assets::ParameterKind::texture, *slot.secondary_texture});
        }
    }
    return submesh;
}

assets::Mesh build_mesh(const Chunk& chunk) {
    assets::Mesh output;
    output.name = "terrain-chunk-" + std::to_string(chunk.chunk_x)
        + "-" + std::to_string(chunk.chunk_y);
    output.bounds_min = chunk.bounds_min;
    output.bounds_max = chunk.bounds_max;
    output.visible = true;
    return output;
}

} // namespace

assets::Model surface_model(const Mesh& mesh, const Chunk& chunk, const Surface& surface) {
    assets::Model model;
    model.source = mesh.source;
    assets::Mesh output = build_mesh(chunk);
    output.name += "-slot-" + std::to_string(static_cast<unsigned>(surface.material_slot));
    output.submeshes.push_back(build_submesh(mesh, surface));
    model.meshes.push_back(std::move(output));
    return model;
}

assets::Model chunk_model(const Mesh& mesh, const Chunk& chunk) {
    assets::Model model;
    model.source = mesh.source;
    assets::Mesh output = build_mesh(chunk);
    output.submeshes.reserve(chunk.surfaces.size());
    for (const Surface& surface : chunk.surfaces) {
        output.submeshes.push_back(build_submesh(mesh, surface));
    }
    model.meshes.push_back(std::move(output));
    return model;
}

namespace {

// Little-endian binary32 and u32 readers over a mini payload. A payload of
// the wrong size is not a value, so the caller keeps its default.
std::optional<float> field_float(const std::vector<std::byte>& bytes, const std::size_t offset = 0) {
    if (bytes.size() < offset + 4) return std::nullopt;
    std::uint32_t raw{};
    for (std::size_t index = 0; index < 4; ++index) {
        raw |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[offset + index])) << (8U * index);
    }
    float value{};
    static_assert(sizeof(value) == sizeof(raw));
    std::memcpy(&value, &raw, sizeof(value));
    if (!std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<std::uint32_t> field_u32(const std::vector<std::byte>& bytes) {
    if (bytes.size() != 4) return std::nullopt;
    std::uint32_t raw{};
    for (std::size_t index = 0; index < 4; ++index) {
        raw |= static_cast<std::uint32_t>(std::to_integer<std::uint8_t>(bytes[index])) << (8U * index);
    }
    return raw;
}

std::optional<assets::Vec3f> field_vec3(const std::vector<std::byte>& bytes) {
    if (bytes.size() != 12) return std::nullopt;
    const auto x = field_float(bytes, 0);
    const auto y = field_float(bytes, 4);
    const auto z = field_float(bytes, 8);
    if (!x || !y || !z) return std::nullopt;
    return assets::Vec3f{*x, *y, *z};
}

struct Mini final {
    std::uint8_t id{};
    std::vector<std::byte> bytes;
};

// 8-bit id, 8-bit length, payload. A truncated tail ends the stream.
std::vector<Mini> parse_minis(const std::vector<std::byte>& payload) {
    std::vector<Mini> result;
    std::size_t offset = 0;
    while (offset + 2 <= payload.size()) {
        const auto id = std::to_integer<std::uint8_t>(payload[offset]);
        const auto size = std::to_integer<std::uint8_t>(payload[offset + 1]);
        if (offset + 2 + size > payload.size()) break;
        result.push_back({id, std::vector<std::byte>(payload.begin() + static_cast<std::ptrdiff_t>(offset + 2),
            payload.begin() + static_cast<std::ptrdiff_t>(offset + 2 + size))});
        offset += 2 + size;
    }
    return result;
}

const assets::RawChunk* child(const std::vector<assets::RawChunk>& chunks, const std::uint32_t id) {
    for (const assets::RawChunk& chunk : chunks) {
        if (chunk.id == id) return &chunk;
    }
    return nullptr;
}

} // namespace

namespace {

// Mini 0x12, one byte: set on a texture that fills the cells it touches.
bool fills_cells(const assets::TerrainMaterial& material) {
    bool result = false;
    for (const assets::RawField& field : material.fields) {
        if (field.id == 0x12 && field.bytes.size() == 1) result = field.bytes[0] != std::byte{0};
    }
    return result;
}

assets::Vec3f highlight(const assets::TerrainMaterial& material) {
    assets::Vec3f result{1.0F, 1.0F, 1.0F};
    for (const assets::RawField& field : material.fields) {
        if (field.id != 0x0b) continue;
        if (const auto value = field_vec3(field.bytes)) result = *value;
    }
    return result;
}

} // namespace

LayerMapping decode_mapping(const assets::TerrainMaterial& material) {
    LayerMapping mapping;
    for (const assets::RawField& field : material.fields) {
        if (field.id == 0x07) {
            if (const auto value = field.bytes.size() == 4 ? field_float(field.bytes) : std::nullopt;
                value && *value > 0.0F) {
                mapping.tile_size = *value;
            }
        } else if (field.id == 0x08) {
            if (const auto value = field.bytes.size() == 4 ? field_float(field.bytes) : std::nullopt) {
                mapping.rotation = *value;
            }
        } else if (field.id == 0x09) {
            if (const auto value = field.bytes.size() == 4 ? field_float(field.bytes) : std::nullopt) {
                mapping.tilt = *value;
            }
        } else if (field.id == 0x0a) {
            if (const auto value = field_vec3(field.bytes)) mapping.tint = *value;
        }
    }
    return mapping;
}

TexGen retail_texgen(const LayerMapping& mapping) {
    const float scale = 1.0F / mapping.tile_size;
    const float c = std::cos(mapping.rotation);
    const float s = std::sin(mapping.rotation);
    const float lean = std::cos(mapping.tilt);
    const float rise = std::sin(mapping.tilt);
    return {
        {c * scale, -s * scale, 0.0F},
        {s * lean * scale, c * lean * scale, -rise * scale},
    };
}

core::Result<BlendMap> blend_map(const assets::Map& map) {
    if (!map.terrain) {
        return fail<BlendMap>(map.source, diagnostic_codes::no_terrain,
            "map has no semantic terrain view; a blend map needs one");
    }
    const assets::Terrain& source = *map.terrain;
    if (source.width < 2 || source.height < 2
        || source.samples.size() != static_cast<std::size_t>(source.width) * source.height
        || !std::isfinite(source.cell_spacing) || source.cell_spacing <= 0.0F) {
        return fail<BlendMap>(map.source, diagnostic_codes::invalid_terrain,
            "terrain grid cannot carry a blend map");
    }
    BlendMap result;
    result.width = source.width;
    result.height = source.height;
    result.cell_spacing = source.cell_spacing;
    std::array<std::uint64_t, 256> counts{};
    for (const assets::TerrainSample& sample : source.samples) {
        const std::uint8_t slot = source.materials.empty() ? std::uint8_t{0} : sample.material_slot;
        if (!source.materials.empty() && slot >= source.materials.size()) {
            return fail<BlendMap>(map.source, diagnostic_codes::invalid_terrain,
                "terrain sample names a material slot outside the descriptor list");
        }
        ++counts[slot];
    }
    const std::vector<bool> holes = hole_slots(source);
    std::array<std::uint8_t, 256> layer_of{};
    for (std::size_t slot = 0; slot < counts.size(); ++slot) {
        if (counts[slot] == 0) continue;
        if (holes[slot]) {
            layer_of[slot] = BlendMap::hole_layer; // at most 255 other slots are left, so no layer has this index
            continue;
        }
        layer_of[slot] = static_cast<std::uint8_t>(result.layers.size());
        BlendLayer layer;
        layer.slot = static_cast<std::uint8_t>(slot);
        layer.samples = counts[slot];
        if (slot < source.materials.size()) {
            layer.mapping = decode_mapping(source.materials[slot]);
            layer.fills_cells = fills_cells(source.materials[slot]);
            layer.highlight = highlight(source.materials[slot]);
        }
        result.layers.push_back(layer);
    }
    result.sample_layers.reserve(source.samples.size());
    for (const assets::TerrainSample& sample : source.samples) {
        result.sample_layers.push_back(layer_of[source.materials.empty() ? 0 : sample.material_slot]);
    }
    return core::Result<BlendMap>::success(std::move(result));
}

GroundHeights ground_heights(const assets::Map& map) {
    GroundHeights result;
    if (!map.terrain || map.terrain->samples.size() != static_cast<std::size_t>(map.terrain->width) * map.terrain->height) return result;
    const assets::Terrain& source = *map.terrain;
    result.width = source.width;
    result.height = source.height;
    result.cell_spacing = static_cast<float>(source.cell_spacing);
    result.samples.reserve(source.samples.size());
    for (const auto& sample : source.samples)
        result.samples.push_back(static_cast<float>(static_cast<double>(sample.height_sample) * source.height_scale));
    return result;
}

std::optional<assets::Vec3f> shadow_landing(const GroundHeights& ground, const assets::Vec3f& from, const assets::Vec3f& toward_light) {
    const double spacing = ground.cell_spacing, columns = ground.width, rows = ground.height;
    const std::array<double, 3> start{from.x, from.y, from.z}, way{-toward_light.x, -toward_light.y, -toward_light.z};
    if (columns < 2 || rows < 2 || !(spacing > 0.0) || !(way[2] < 0.0) || !std::isfinite(way[0]) || !std::isfinite(way[1])
        || !(start[0] >= 0.0) || !(start[1] >= 0.0) || start[0] > (columns - 1) * spacing || start[1] > (rows - 1) * spacing) return std::nullopt;
    double column = std::min(std::floor(start[0] / spacing), columns - 2), row = std::min(std::floor(start[1] / spacing), rows - 2);
    // The height of the ray above the ground of the present cell, between that cell's four samples.
    const auto above = [&](const double at) {
        const auto sample = [&](const double dx, const double dy) {
            return static_cast<double>(ground.samples[static_cast<std::size_t>(row + dy) * ground.width + static_cast<std::size_t>(column + dx)]);
        };
        const double u = (start[0] + way[0] * at) / spacing - column, v = (start[1] + way[1] * at) / spacing - row;
        return start[2] + way[2] * at - ((sample(0, 0) * (1 - u) + sample(1, 0) * u) * (1 - v) + (sample(0, 1) * (1 - u) + sample(1, 1) * u) * v);
    };
    const auto point = [&](const double at) {
        return assets::Vec3f{static_cast<float>(start[0] + way[0] * at), static_cast<float>(start[1] + way[1] * at), static_cast<float>(start[2] + way[2] * at)};
    };
    if (above(0.0) < 0.0) return std::nullopt;
    if (way[0] == 0.0 && way[1] == 0.0) return point(above(0.0) / -way[2]);
    // Cell by cell. Inside one, the height above the ground is a quadratic of the way, so no crest is stepped over.
    const auto leaves = [&](const std::size_t axis, const double cell) {
        return way[axis] == 0.0 ? std::numeric_limits<double>::infinity() : ((cell + (way[axis] > 0.0 ? 1.0 : 0.0)) * spacing - start[axis]) / way[axis];
    };
    double entered = 0.0;
    while (column >= 0.0 && row >= 0.0 && column <= columns - 2 && row <= rows - 2) {
        const double by_column = leaves(0, column), by_row = leaves(1, row), left = std::max(entered, std::min(by_column, by_row));
        const double first = above(entered), last = above(left), bend = 2.0 * (first + last - 2.0 * above((entered + left) * 0.5)), slope = last - first - bend;
        if (first <= 0.0) return point(entered);
        double meets = last <= 0.0 ? 1.0 : std::numeric_limits<double>::infinity();
        if (const double inner = slope * slope - 4.0 * bend * first; inner >= 0.0) {
            const double half = -0.5 * (slope + std::copysign(std::sqrt(inner), slope));
            if (half != 0.0 && first / half >= 0.0) meets = std::min(meets, first / half);
            if (bend != 0.0 && half / bend >= 0.0) meets = std::min(meets, half / bend);
        }
        if (meets <= 1.0) return point(entered + (left - entered) * meets);
        if (by_column <= by_row) column += way[0] > 0.0 ? 1.0 : -1.0;
        else row += way[1] > 0.0 ? 1.0 : -1.0;
        entered = left;
    }
    return std::nullopt;
}

std::vector<assets::Vec3f> corner_normals(const assets::Map& map) {
    std::vector<assets::Vec3f> normals;
    if (!map.terrain || map.terrain->samples.size() != static_cast<std::size_t>(map.terrain->width) * map.terrain->height) {
        return normals;
    }
    const assets::Terrain& source = *map.terrain;
    normals.reserve(source.samples.size());
    const double span = 8.0 * source.cell_spacing; // the weights 1, 2, 1 over two cells
    for (std::int64_t y = 0; y < source.height; ++y) {
        for (std::int64_t x = 0; x < source.width; ++x) {
            double slope_x = 0.0, slope_y = 0.0;
            for (std::int64_t side = -1; side <= 1; ++side) {
                const double weight = side == 0 ? 2.0 : 1.0;
                slope_x += weight * (source_height(source, x + 1, y + side) - source_height(source, x - 1, y + side));
                slope_y += weight * (source_height(source, x + side, y + 1) - source_height(source, x + side, y - 1));
            }
            slope_x /= span;
            slope_y /= span;
            const double length = std::hypot(slope_x, slope_y, 1.0);
            normals.push_back({static_cast<float>(-slope_x / length), static_cast<float>(-slope_y / length),
                               static_cast<float>(1.0 / length)});
        }
    }
    return normals;
}

CellLayers cell_layers(const BlendMap& map, const std::uint32_t column, const std::uint32_t row) {
    const auto sample = [&map](const std::uint32_t x, const std::uint32_t y) {
        return map.sample_layers[static_cast<std::size_t>(y) * map.width + x];
    };
    const auto cell_corners = [&sample](const std::uint32_t x, const std::uint32_t y) {
        return std::array<std::uint8_t, 4>{sample(x, y), sample(x + 1, y), sample(x, y + 1), sample(x + 1, y + 1)};
    };
    // GND-03/04: a layer covers the whole cell where it is the lowest one, and wherever it touches when it is marked.
    const auto covers = [&](const std::uint8_t layer, const std::uint32_t x, const std::uint32_t y) {
        const auto corners = cell_corners(x, y);
        if (std::find(corners.begin(), corners.end(), layer) == corners.end()) return false;
        return map.layers[layer].fills_cells || *std::min_element(corners.begin(), corners.end()) == layer;
    };
    const auto corners = cell_corners(column, row);
    // LWD-24, GND-06: a hole is no layer. Its index is above every layer's, so the lowest layer beside it covers the cell.
    const auto hole = [&map](const std::uint8_t layer) { return layer >= map.layers.size(); };
    if (std::all_of(corners.begin(), corners.end(), hole)) return {};
    if (corners[0] == corners[1] && corners[0] == corners[2] && corners[0] == corners[3]) {
        return {.layer = {corners[0]}, .corners = {0x0F}, .count = 1};
    }
    auto order = corners;
    std::sort(order.begin(), order.end());
    CellLayers result;
    for (std::size_t index = 0; index < order.size(); ++index) {
        const std::uint8_t layer = order[index];
        if (hole(layer)) break; // sorted: only holes are left
        if (index > 0 && order[index - 1] == layer) continue;
        std::uint8_t mask = covers(layer, column, row) ? std::uint8_t{0x0F} : std::uint8_t{0};
        for (std::uint32_t corner = 0; corner < 4 && mask != 0x0F; ++corner) {
            const std::uint32_t x = column + (corner & 1U), y = row + (corner >> 1U);
            bool full = corners[corner] == layer;
            // GND-05: the corner is shared with the neighbour cells of the same patch, so a neighbour this layer covers
            // raises it here too.
            for (std::uint32_t around = 0; around < 4 && !full; ++around) {
                const std::uint32_t right = x + (around & 1U), upper = y + (around >> 1U); // the cell's far corner
                if (right == 0 || upper == 0 || right >= map.width || upper >= map.height) continue;
                if ((right - 1) / patch_cells != column / patch_cells || (upper - 1) / patch_cells != row / patch_cells) continue;
                full = covers(layer, right - 1, upper - 1);
            }
            if (full) mask = static_cast<std::uint8_t>(mask | (1U << corner));
        }
        if (mask == 0x0F) result = {}; // everything below is hidden
        result.layer[result.count] = layer;
        result.corners[result.count] = mask;
        ++result.count;
    }
    return result;
}

CellLayers table_layers(const BlendMap& map, const std::uint32_t column, const std::uint32_t row) {
    CellLayers cell = cell_layers(map, column, row);
    if (cell.count != 0) return cell;
    // Neighbours along a line first, then across a corner.
    constexpr std::array<std::array<int, 2>, 8> around{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}}};
    for (const auto& [x, y] : around) {
        const auto beside = static_cast<std::int64_t>(column) + x, above = static_cast<std::int64_t>(row) + y;
        if (beside < 0 || above < 0 || beside + 1 >= map.width || above + 1 >= map.height) continue;
        const CellLayers drawn = cell_layers(map, static_cast<std::uint32_t>(beside), static_cast<std::uint32_t>(above));
        if (drawn.count != 0) return {.layer = {drawn.layer[0]}, .corners = {0x0F}, .count = 1};
    }
    return cell;
}

std::vector<LayerWeight> blend_weights(const BlendMap& map, const float x, const float y) {
    std::vector<LayerWeight> result;
    if (map.width < 2 || map.height < 2 || map.sample_layers.size()
            != static_cast<std::size_t>(map.width) * map.height || !(map.cell_spacing > 0.0F)) {
        return result;
    }
    const float gx = x / map.cell_spacing;
    const float gy = y / map.cell_spacing;
    const float cell_x = std::clamp(std::floor(gx), 0.0F, static_cast<float>(map.width - 2));
    const float cell_y = std::clamp(std::floor(gy), 0.0F, static_cast<float>(map.height - 2));
    const float fx = std::clamp(gx - cell_x, 0.0F, 1.0F);
    const float fy = std::clamp(gy - cell_y, 0.0F, 1.0F);
    const std::array<float, 4> corner_weights{
        (1.0F - fx) * (1.0F - fy), fx * (1.0F - fy), (1.0F - fx) * fy, fx * fy};
    const CellLayers cell = cell_layers(map, static_cast<std::uint32_t>(cell_x), static_cast<std::uint32_t>(cell_y));
    float shown = 1.0F; // what the layers above leave open
    for (std::size_t index = cell.count; index-- > 0;) {
        float cover = 0.0F;
        for (std::size_t corner = 0; corner < corner_weights.size(); ++corner) {
            if ((cell.corners[index] >> corner & 1U) != 0) cover += corner_weights[corner];
        }
        if (index == 0) cover = 1.0F;
        if (cover * shown > 0.0F) result.push_back({cell.layer[index], cover * shown});
        shown *= 1.0F - cover;
    }
    std::reverse(result.begin(), result.end());
    return result;
}

std::optional<WaterPlane> water_header(const assets::Map& map) {
    const auto header = std::find_if(map.water_records.begin(), map.water_records.end(),
        [](const assets::WaterRecord& record) { return record.chunk_path == "1/257/0"; });
    if (header == map.water_records.end()) return std::nullopt;
    WaterPlane plane;
    bool family_found = false;
    for (const assets::RawField& field : header->fields) {
        if (field.id == 0x16) {
            if (const auto value = field_u32(field.bytes)) {
                plane.family = *value;
                family_found = true;
            }
        } else if (field.id == 0x15) {
            if (const auto value = field.bytes.size() == 4 ? field_float(field.bytes) : std::nullopt) {
                plane.height = *value;
            }
        } else if (field.id == 0x1a) {
            if (const auto value = field_vec3(field.bytes)) plane.color = *value;
        } else if (field.id == 0x20) {
            if (const auto value = field.bytes.size() == 4 ? field_float(field.bytes) : std::nullopt) {
                plane.alpha = std::clamp(*value, 0.0F, 1.0F);
            }
        } else if (field.id == 0x17 || field.id == 0x18 || field.id == 0x19 || field.id == 0x21 || field.id == 0x22) {
            const auto value = field.bytes.size() == 4 ? field_float(field.bytes) : std::nullopt;
            if (!value) continue;
            if (field.id == 0x17) plane.mirror_share = *value;
            else if (field.id == 0x18) plane.mirror_distortion = *value;
            else if (field.id == 0x19) plane.below_distortion = *value;
            else if (field.id == 0x21) plane.fade_depth = *value;
            else plane.edge_opacity = *value;
        }
    }
    if (!family_found) return std::nullopt;
    for (const assets::TextureReference& texture : map.water_textures) {
        if (texture.field_id == 0x1d) plane.bump_texture = texture.logical_name;
        else if (texture.field_id == 0x1e) plane.base_texture = texture.logical_name;
        else if (texture.field_id == 0x1f) plane.third_texture = texture.logical_name;
    }
    const assets::RawChunk* main = child(map.chunks, 1);
    const assets::RawChunk* bundle = main ? child(main->children, 257) : nullptr;
    for (std::size_t index = 0; bundle && index < plane.scrolls.size(); ++index) {
        const assets::RawChunk* record = child(bundle->children, static_cast<std::uint32_t>(7 + index));
        if (!record || record->children.empty()) continue;
        TextureScroll& scroll = plane.scrolls[index];
        for (const Mini& mini : parse_minis(record->children.front().payload)) {
            const auto value = mini.bytes.size() == 4 ? field_float(mini.bytes) : std::nullopt;
            if (!value) continue;
            if (mini.id == 0 && *value != 0.0F) scroll.size = *value;
            else if (mini.id == 1) scroll.turn = *value;
            else if (mini.id == 2) scroll.speed = *value;
            else if (mini.id == 3) scroll.direction = *value;
        }
    }
    return plane;
}

std::optional<WaterPlane> water_plane(const assets::Map& map) {
    auto plane = water_header(map);
    if (plane && plane->family != 0) return plane;
    return std::nullopt;
}

float water_opacity(const WaterPlane& plane, const float depth) noexcept {
    // A depth of 0 in the map keeps the original's default of 10.
    const float fade = plane.fade_depth != 0.0F ? plane.fade_depth : 10.0F;
    const float share = std::clamp(depth / fade, 0.0F, 1.0F);
    return std::clamp(plane.edge_opacity + (1.0F - plane.edge_opacity) * share, 0.0F, 1.0F);
}

ScrollRows scroll_rows(const TextureScroll& scroll) noexcept {
    const float along = std::cos(scroll.turn) / scroll.size;
    const float across = std::sin(scroll.turn) / scroll.size;
    return {{along, across}, {-across, along},
        {scroll.speed * std::cos(scroll.direction), scroll.speed * std::sin(scroll.direction)}};
}

assets::Model water_model(
    const WaterPlane& plane, const assets::Map& map, const bool visible_only, const std::size_t wanted_block) {
    assets::Model model;
    model.source = map.source;
    if (!map.terrain) return model;
    const assets::Terrain& ground = *map.terrain;
    const std::size_t width = ground.width;
    const std::size_t height = ground.height;
    if (width < 2 || height < 2 || ground.samples.size() != width * height) return model;
    const auto depth = [&](const std::size_t x, const std::size_t y) {
        return plane.height - static_cast<float>(ground.samples[y * width + x].height_sample) * ground.height_scale;
    };
    const std::vector<bool> holes = hole_slots(ground);
    // LWD-01: the plane is there where a corner lies below the water or is a hole. Over a hole that stands above the water it is
    // there with the opacity of the edge, mostly 0: `visible_only` leaves such a cell out.
    const auto dry = [&](const std::size_t x, const std::size_t y) {
        return depth(x, y) <= 0.0F && (!holes[ground.samples[y * width + x].material_slot]
            || (visible_only && water_opacity(plane, depth(x, y)) <= 0.0F));
    };
    const std::size_t block = std::clamp<std::size_t>(wanted_block, 1, water_block); // 129 x 129 vertices stay under the 16-bit index bound
    constexpr std::uint16_t unused = std::numeric_limits<std::uint16_t>::max();
    std::vector<std::uint16_t> slots;
    for (std::size_t top = 0; top + 1 < height; top += block) {
        for (std::size_t left = 0; left + 1 < width; left += block) {
            const std::size_t right = std::min(left + block, width - 1);
            const std::size_t bottom = std::min(top + block, height - 1);
            const std::size_t row = right - left + 1;
            slots.assign(row * (bottom - top + 1), unused);
            assets::Submesh surface;
            surface.shader = "eawr-water-plane";
            assets::Mesh mesh;
            mesh.bounds_min = lowest_bound;
            mesh.bounds_max = highest_bound;
            const auto corner = [&](const std::size_t x, const std::size_t y) {
                std::uint16_t& slot = slots[(y - top) * row + x - left];
                if (slot == unused) {
                    slot = static_cast<std::uint16_t>(surface.vertices.size());
                    assets::Vertex vertex;
                    vertex.position = {static_cast<float>(x) * ground.cell_spacing, static_cast<float>(y) * ground.cell_spacing, plane.height};
                    vertex.normal = {0.0F, 0.0F, 1.0F};
                    vertex.texcoord[0] = {vertex.position.x / 256.0F, vertex.position.y / 256.0F}; // the stand-in's
                    vertex.color = {1.0F, 1.0F, 1.0F, water_opacity(plane, depth(x, y))};
                    expand(mesh.bounds_min, mesh.bounds_max, vertex.position);
                    surface.vertices.push_back(vertex);
                }
                return slot;
            };
            for (std::size_t y = top; y < bottom; ++y) {
                for (std::size_t x = left; x < right; ++x) {
                    if (dry(x, y) && dry(x + 1, y) && dry(x + 1, y + 1) && dry(x, y + 1)) continue;
                    const std::array<std::uint16_t, 4> cell{corner(x, y), corner(x + 1, y), corner(x + 1, y + 1), corner(x, y + 1)};
                    for (const std::size_t index : {0U, 1U, 2U, 0U, 2U, 3U}) surface.indices.push_back(cell[index]);
                }
            }
            if (surface.indices.empty()) continue;
            mesh.name = "water-plane";
            mesh.visible = true;
            mesh.submeshes.push_back(std::move(surface));
            model.meshes.push_back(std::move(mesh));
        }
    }
    return model;
}

Rivers rivers(const assets::Map& map) {
    Rivers result;
    const assets::RawChunk* main = child(map.chunks, 1);
    const assets::RawChunk* bundle = main ? child(main->children, 257) : nullptr;
    const assets::RawChunk* waves = bundle ? child(bundle->children, 9) : nullptr;
    if (!waves) return result;
    for (const assets::RawChunk& group : waves->children) {
        if (group.id != 256 || !group.group) continue;
        River river;
        if (const auto* parameters = child(group.children, 257)) {
            for (const Mini& mini : parse_minis(parameters->payload)) {
                const auto number = [&mini](float& target) {
                    if (mini.bytes.size() != 4) return;
                    if (const auto value = field_float(mini.bytes)) target = *value;
                };
                const auto flag = [&mini](bool& target) {
                    if (mini.bytes.size() == 1) target = mini.bytes[0] != std::byte{0};
                };
                switch (mini.id) {
                case 0x01: if (const auto value = field_u32(mini.bytes)) river.mode = *value; break;
                case 0x02: if (const auto value = field_u32(mini.bytes)) river.section = *value; break;
                case 0x03: number(river.flow); break;
                case 0x04: number(river.cross_flow); break;
                case 0x05: number(river.opacity); break;
                case 0x0a: number(river.start_opacity); break;
                case 0x0b: number(river.end_opacity); break;
                case 0x0c: number(river.custom_height); break;
                case 0x0d: number(river.tile_length); break;
                case 0x0e: flag(river.clamp_along); break;
                case 0x0f: flag(river.clamp_across); break;
                case 0x10: if (const auto value = field_u32(mini.bytes)) river.type = *value; break;
                default: break;
                }
            }
        }
        if (const auto* points = child(group.children, 258)) {
            for (const Mini& mini : parse_minis(points->payload)) {
                if (mini.id != 0x07) continue;
                if (const auto value = field_vec3(mini.bytes)) river.points.push_back(*value);
            }
        }
        if (const auto* name = child(group.children, 259)) {
            for (const std::byte value : name->payload) {
                const auto character = std::to_integer<unsigned char>(value);
                if (character == 0) break;
                if (character < 0x20 || character >= 0x7f) {
                    river.texture.clear();
                    break;
                }
                river.texture.push_back(static_cast<char>(character));
            }
        }
        if (const auto* widths = child(group.children, 260)) {
            for (const Mini& mini : parse_minis(widths->payload)) {
                if (mini.id != 0x08 || mini.bytes.size() != 4) continue;
                if (const auto value = field_float(mini.bytes)) river.widths.push_back(*value);
            }
        }
        if (const auto* strip = child(group.children, 261)) {
            for (const Mini& mini : parse_minis(strip->payload)) {
                if (mini.id != 0x09 || mini.bytes.size() != 4) continue;
                if (const auto value = field_float(mini.bytes)) river.strip.push_back(*value);
            }
        }
        if (river.points.size() < 2 || river.points.size() != river.widths.size()) {
            ++result.skipped;
            continue;
        }
        result.rivers.push_back(std::move(river));
    }
    return result;
}

Rivers visible_rivers(const assets::Map& map) {
    return rivers(map);
}

namespace {

struct GroundPoint final {
    float height{};
    assets::Vec3f normal{0.0F, 0.0F, 1.0F};
};

// Height and normal between the four samples around source (x, y), clamped to the grid.
GroundPoint ground_point(const assets::Terrain& source, const float x, const float y) {
    GroundPoint result;
    if (source.width < 2 || source.height < 2 || !(source.cell_spacing > 0.0F)
        || source.samples.size() != static_cast<std::size_t>(source.width) * source.height) {
        return result;
    }
    const float gx = std::clamp(x / source.cell_spacing, 0.0F, static_cast<float>(source.width - 1));
    const float gy = std::clamp(y / source.cell_spacing, 0.0F, static_cast<float>(source.height - 1));
    const std::uint32_t column = std::min(static_cast<std::uint32_t>(gx), source.width - 2);
    const std::uint32_t row = std::min(static_cast<std::uint32_t>(gy), source.height - 2);
    const float fx = gx - static_cast<float>(column);
    const float fy = gy - static_cast<float>(row);
    assets::Vec3f normal{0.0F, 0.0F, 0.0F};
    for (std::uint32_t corner = 0; corner < 4; ++corner) {
        const std::uint32_t dx = corner & 1U, dy = corner >> 1U;
        const float weight = (dx != 0 ? fx : 1.0F - fx) * (dy != 0 ? fy : 1.0F - fy);
        const assets::Vec3f sample = source_normal(source, column + dx, row + dy);
        result.height += weight * static_cast<float>(source_height(source, column + dx, row + dy));
        normal = {normal.x + weight * sample.x, normal.y + weight * sample.y, normal.z + weight * sample.z};
    }
    const float length = std::hypot(normal.x, normal.y, normal.z);
    if (length > 0.0F) result.normal = {normal.x / length, normal.y / length, normal.z / length};
    return result;
}

// One span of a natural cubic spline, t in 0..1.
struct Cubic final {
    float a{}, b{}, c{}, d{};
    [[nodiscard]] float at(const float t) const { return ((d * t + c) * t + b) * t + a; }
    [[nodiscard]] float slope(const float t) const { return (3.0F * d * t + 2.0F * c) * t + b; }
};

// The spans through at least two values: slopes continuous, no curvature at either end.
std::vector<Cubic> natural_cubic(const std::vector<float>& values) {
    const std::size_t last = values.size() - 1;
    std::vector<float> gamma(values.size()), slope(values.size());
    gamma[0] = 0.5F;
    slope[0] = 3.0F * (values[1] - values[0]) * gamma[0];
    for (std::size_t index = 1; index <= last; ++index) {
        gamma[index] = 1.0F / ((index == last ? 2.0F : 4.0F) - gamma[index - 1]);
        slope[index] = (3.0F * (values[std::min(index + 1, last)] - values[index - 1]) - slope[index - 1]) * gamma[index];
    }
    for (std::size_t index = last; index-- > 0;) slope[index] -= gamma[index] * slope[index + 1];
    std::vector<Cubic> spans;
    spans.reserve(last);
    for (std::size_t index = 0; index < last; ++index) {
        const float step = values[index + 1] - values[index];
        spans.push_back({values[index], slope[index], 3.0F * step - 2.0F * slope[index] - slope[index + 1],
                         slope[index] + slope[index + 1] - 2.0F * step});
    }
    return spans;
}

struct TrackSection final {
    float x{}, y{};       // the centre line
    float right_x{}, right_y{}; // unit vector to the right of the direction of travel
    float width{};
    float travelled{};    // curve length from the start, height included
};

// TT-02: each span gets one cross-section per `section` units of its own length, 1 to 100 of them.
std::vector<TrackSection> track_sections(const River& river) {
    std::vector<float> xs, ys, zs;
    for (const assets::Vec3f& point : river.points) {
        xs.push_back(point.x);
        ys.push_back(point.y);
        zs.push_back(point.z);
    }
    const auto x = natural_cubic(xs), y = natural_cubic(ys), z = natural_cubic(zs);
    std::vector<TrackSection> sections;
    float travelled = 0.0F;
    float right_x = 0.0F, right_y = -1.0F;
    const auto add = [&](const std::size_t span, const float t, const float width, const float length) {
        const float tx = x[span].slope(t), ty = y[span].slope(t);
        // A standing or purely vertical curve keeps the last heading.
        if (const float flat = std::hypot(tx, ty); flat > 1.0e-4F) {
            right_x = ty / flat;
            right_y = -tx / flat;
        }
        sections.push_back({x[span].at(t), y[span].at(t), right_x, right_y, width, length});
    };
    for (std::size_t span = 0; span < x.size(); ++span) {
        const auto speed = [&](const float t) {
            return std::hypot(x[span].slope(t), y[span].slope(t), z[span].slope(t));
        };
        // Simpson's rule on fixed steps; the curve is smooth within a span.
        const auto length_to = [&](const float t) {
            constexpr int steps = 16;
            const float h = t / static_cast<float>(steps);
            float sum = speed(0.0F) + speed(t);
            for (int step = 1; step < steps; ++step) sum += (step % 2 == 0 ? 2.0F : 4.0F) * speed(h * static_cast<float>(step));
            return sum * h / 3.0F;
        };
        const float length = length_to(1.0F);
        const float wanted = std::ceil(length / static_cast<float>(std::max(river.section, 1U)));
        const int count = static_cast<int>(std::clamp(wanted, 1.0F, 100.0F));
        if (span == 0) add(0, 0.0F, river.widths[0], 0.0F);
        for (int step = 1; step <= count; ++step) {
            const float t = static_cast<float>(step) / static_cast<float>(count);
            add(span, t, river.widths[span] + (river.widths[span + 1] - river.widths[span]) * t, travelled + length_to(t));
        }
        travelled += length;
    }
    return sections;
}

} // namespace

assets::Model river_model(const River& river, const assets::Map& map) {
    assets::Model model;
    if (river.points.size() < 3 || river.points.size() != river.widths.size() || river.strip.size() < 2 || !map.terrain) return model;
    const std::vector<TrackSection> sections = track_sections(river);
    const std::size_t lanes = river.strip.size();
    if (sections.size() * lanes > std::numeric_limits<std::uint16_t>::max()) return model;
    const auto header = river.type == 0 ? water_header(map) : std::nullopt;
    const float length = sections.back().travelled;
    // TT-04: one repeat per tile length, or one along the whole track.
    const float repeat = river.tile_length != 0.0F ? river.tile_length : length;
    assets::Submesh submesh;
    submesh.shader = "eawr-river";
    if (!river.texture.empty()) {
        submesh.parameters.push_back({"BaseTexture", assets::ParameterKind::texture, river.texture});
    }
    assets::Vec3f minimum = lowest_bound;
    assets::Vec3f maximum = highest_bound;
    for (std::size_t index = 0; index < sections.size(); ++index) {
        const TrackSection& section = sections[index];
        const float half = section.width * 0.5F;
        // TT-03: the whole cross-section takes one height and one normal: a river's from the ground under its
        // centre line, a road's from under its right edge, a water track's from the water level.
        GroundPoint ground;
        if (river.type == 0) {
            ground.height = (header ? header->height : 0.0F) + 1.0F;
        } else if (river.type == 2) {
            ground = ground_point(*map.terrain, section.x, section.y);
            ground.height += river.custom_height;
        } else {
            ground = ground_point(*map.terrain, section.x + section.right_x * half, section.y + section.right_y * half);
        }
        for (std::size_t lane = 0; lane < lanes; ++lane) {
            const float across = static_cast<float>(lane) / static_cast<float>(lanes - 1);
            const float offset = (1.0F - 2.0F * across) * half;
            // TT-05: opacity of the track and of the strip line, times the end shares at both ends.
            float alpha = river.opacity * river.strip[lane];
            if (index == 0) alpha *= river.start_opacity;
            if (index + 1 == sections.size()) alpha *= river.end_opacity;
            assets::Vertex vertex;
            vertex.position = {section.x + section.right_x * offset, section.y + section.right_y * offset, ground.height};
            vertex.normal = ground.normal;
            vertex.texcoord[0] = {repeat > 0.0F ? section.travelled / repeat : 0.0F, across};
            vertex.color = {0.0F, 0.0F, 0.0F, std::clamp(alpha, 0.0F, 1.0F)};
            expand(minimum, maximum, vertex.position);
            submesh.vertices.push_back(vertex);
        }
        if (index == 0) continue;
        const std::size_t base = (index - 1) * lanes;
        for (std::size_t lane = 0; lane + 1 < lanes; ++lane) {
            // The diagonals alternate, so a strip of three lines folds evenly around its middle.
            const std::size_t a = base + lane, b = a + 1, c = a + lanes, d = c + 1;
            const std::array<std::size_t, 6> quad = lane % 2 == 0
                ? std::array<std::size_t, 6>{a, b, d, a, d, c} : std::array<std::size_t, 6>{a, b, c, b, d, c};
            for (const std::size_t corner : quad) submesh.indices.push_back(static_cast<std::uint16_t>(corner));
        }
    }
    assets::Mesh mesh;
    mesh.name = "river";
    mesh.bounds_min = minimum;
    mesh.bounds_max = maximum;
    mesh.visible = true;
    mesh.submeshes.push_back(std::move(submesh));
    model.meshes.push_back(std::move(mesh));
    return model;
}

assets::Model cover_ground(const assets::Model& strip, const std::size_t lines, const assets::Map& map) {
    if (strip.meshes.empty() || strip.meshes[0].submeshes.empty() || !map.terrain || lines < 2) return strip;
    const std::vector<assets::Vertex>& source = strip.meshes[0].submeshes[0].vertices;
    const std::size_t sections = source.size() / lines;
    if (sections < 2) return strip;
    const auto distance = [&source](const std::size_t a, const std::size_t b) {
        return std::hypot(source[a].position.x - source[b].position.x, source[a].position.y - source[b].position.y);
    };
    // Half a ground cell between two vertices, coarser only where 16-bit indices would run out.
    float spacing = std::max(map.terrain->cell_spacing * 0.5F, 1.0F);
    std::vector<std::size_t> along(sections - 1);
    std::size_t across = 1, rows = 1;
    for (int attempt = 0; attempt < 8; ++attempt, spacing *= 2.0F) {
        const auto pieces = [&spacing](const float length) {
            return static_cast<std::size_t>(std::max(std::ceil(length / spacing), 1.0F));
        };
        across = rows = 1;
        for (std::size_t section = 0; section < sections; ++section) {
            const std::size_t first = section * lines;
            for (std::size_t line = 0; line + 1 < lines; ++line) across = std::max(across, pieces(distance(first + line, first + line + 1)));
            if (section + 1 == sections) break;
            along[section] = std::max(pieces(distance(first, first + lines)),
                                      pieces(distance(first + lines - 1, first + 2 * lines - 1)));
            rows += along[section];
        }
        if (rows * ((lines - 1) * across + 1) <= std::numeric_limits<std::uint16_t>::max()) break;
    }
    const std::size_t columns = (lines - 1) * across + 1;
    if (rows * columns > std::numeric_limits<std::uint16_t>::max()) return strip;

    const auto mix = [](const assets::Vertex& a, const assets::Vertex& b, const float t) {
        const auto lerp = [t](const float from, const float to) { return from + (to - from) * t; };
        assets::Vertex result;
        result.position = {lerp(a.position.x, b.position.x), lerp(a.position.y, b.position.y), lerp(a.position.z, b.position.z)};
        result.normal = {lerp(a.normal.x, b.normal.x), lerp(a.normal.y, b.normal.y), lerp(a.normal.z, b.normal.z)};
        const float length = std::hypot(result.normal.x, result.normal.y, result.normal.z);
        if (length > 0.0F) result.normal = {result.normal.x / length, result.normal.y / length, result.normal.z / length};
        result.texcoord[0] = {lerp(a.texcoord[0].x, b.texcoord[0].x), lerp(a.texcoord[0].y, b.texcoord[0].y)};
        result.color = {0.0F, 0.0F, 0.0F, lerp(a.color.w, b.color.w)};
        return result;
    };
    assets::Model model = strip;
    assets::Submesh& submesh = model.meshes[0].submeshes[0];
    submesh.vertices.clear();
    submesh.indices.clear();
    submesh.vertices.reserve(rows * columns);
    const float reach = spacing * 0.5F;
    const auto add_row = [&](const std::size_t section, const float t) {
        for (std::size_t column = 0; column < columns; ++column) {
            const std::size_t line = std::min(column / across, lines - 2);
            const float u = static_cast<float>(column - line * across) / static_cast<float>(across);
            const std::size_t near_line = section * lines + line;
            const std::size_t far_line = std::min(section + 1, sections - 1) * lines + line;
            assets::Vertex vertex = mix(mix(source[near_line], source[near_line + 1], u),
                                        mix(source[far_line], source[far_line + 1], u), t);
            float highest = std::numeric_limits<float>::lowest();
            for (const float dx : {-reach, 0.0F, reach}) {
                for (const float dy : {-reach, 0.0F, reach}) {
                    highest = std::max(highest, ground_point(*map.terrain, vertex.position.x + dx, vertex.position.y + dy).height);
                }
            }
            vertex.color.x = std::clamp((highest - vertex.position.z) / track_cover_scale, 0.0F, 1.0F);
            submesh.vertices.push_back(vertex);
        }
    };
    for (std::size_t section = 0; section + 1 < sections; ++section) {
        for (std::size_t step = 0; step < along[section]; ++step) {
            add_row(section, static_cast<float>(step) / static_cast<float>(along[section]));
        }
    }
    add_row(sections - 1, 0.0F);
    for (std::size_t row = 0; row + 1 < rows; ++row) {
        for (std::size_t column = 0; column + 1 < columns; ++column) {
            const std::size_t a = row * columns + column, b = a + 1, c = a + columns, d = c + 1;
            for (const std::size_t corner : {a, b, d, a, d, c}) submesh.indices.push_back(static_cast<std::uint16_t>(corner));
        }
    }
    return model;
}

} // namespace eawr::presentation::terrain
