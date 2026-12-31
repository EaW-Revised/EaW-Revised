#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/core/result.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::terrain {

// TED sample data is right-handed X-right/Y-forward/Z-up with 20-unit cells and
// a 25/512 height scale (see the TED coordinate behaviour note in
// docs/asset-formats.md).  Geometry produced here stays in that source basis,
// exactly like `assets::Model` does, because the single documented
// asset-to-render conversion `(x, y, z) -> (x, z, -y)` belongs at the one
// existing Godot upload boundary.  Converting here as well would rotate the
// terrain twice.  `asset_to_render` is provided for a consumer that needs a
// render-basis value of its own, such as a camera framed on the map bounds.
[[nodiscard]] constexpr assets::Vec3f asset_to_render(const assets::Vec3f value) noexcept {
    return {value.x, value.z, -value.y};
}

// Index buffers are 16-bit, so a chunk must stay under 65,536 vertices.  A
// 32x32-cell chunk is 33x33 = 1,089 vertices and 2,048 triangles, which leaves
// the bound uncontested rather than merely satisfied.
inline constexpr std::uint32_t default_chunk_cells = 32;
inline constexpr std::uint32_t max_chunk_cells = 128;

struct BuildOptions final {
    std::uint32_t chunk_cells{default_chunk_cells};
};

// One drawable run inside a chunk, split by the material slot of each cell's
// anchor sample. The split only groups geometry: the map mode draws every
// surface with one blended material (see BlendMap below).
struct Surface final {
    std::uint8_t material_slot{};
    std::vector<assets::Vertex> vertices;
    std::vector<std::uint16_t> indices;
};

struct Chunk final {
    std::uint32_t chunk_x{};
    std::uint32_t chunk_y{};
    std::uint32_t cell_origin_x{};
    std::uint32_t cell_origin_y{};
    std::uint32_t cells_x{};
    std::uint32_t cells_y{};
    // Source-basis bounds of this chunk's own geometry.
    assets::Vec3f bounds_min{};
    assets::Vec3f bounds_max{};
    // Ordered by ascending material slot, so chunk contents are deterministic.
    std::vector<Surface> surfaces;
};

// Which TERRAIN-family effect a material slot's declared textures select, and
// what each texture resolves to.  The selection rule is recorded with the
// result so a reader never has to infer it from the numbers.
enum class SurfaceEffect : std::uint8_t {
    // No primary texture is declared; nothing is selected and nothing is
    // guessed.
    undeclared,
    // One declared diffuse texture and no declared normal map.
    terrain_render_bump_nobump,
    // Two declared diffuse textures, which is what the dual effect's
    // DiffuseTexture0/DiffuseTexture1/BlendTexture samplers take.
    terrain_render_bump_dual,
};

[[nodiscard]] constexpr std::string_view effect_program(const SurfaceEffect effect) noexcept {
    switch (effect) {
    case SurfaceEffect::terrain_render_bump_nobump: return "TerrainRenderBump.fx";
    case SurfaceEffect::terrain_render_bump_dual: return "TerrainRenderBumpDual.fx";
    case SurfaceEffect::undeclared: break;
    }
    return {};
}

[[nodiscard]] constexpr std::string_view effect_technique(const SurfaceEffect effect) noexcept {
    switch (effect) {
    case SurfaceEffect::terrain_render_bump_nobump: return "nobump";
    case SurfaceEffect::terrain_render_bump_dual: return "bump";
    case SurfaceEffect::undeclared: break;
    }
    return {};
}

[[nodiscard]] constexpr std::string_view effect_pass(const SurfaceEffect effect) noexcept {
    switch (effect) {
    case SurfaceEffect::terrain_render_bump_nobump: return "nobump_p0";
    case SurfaceEffect::terrain_render_bump_dual: return "bump_p0";
    case SurfaceEffect::undeclared: break;
    }
    return {};
}

// A declared reference is one that actually names something.  A TED material
// descriptor can carry a present-but-empty texture mini, and treating that as a
// declared texture would report a selector the map never asked for.
[[nodiscard]] bool declared(const std::optional<std::string>& name);

// LWD-24 (docs/behaviour/land-water-draw.md): one flag per material slot, set where the ground is a hole. Drawing only: heights,
// movement, sight and the mouse read the map's own samples.
[[nodiscard]] std::vector<bool> hole_slots(const assets::Terrain& ground);
[[nodiscard]] bool has_holes(const assets::Terrain& ground);

struct MaterialSlot final {
    std::uint8_t slot{};
    SurfaceEffect effect{SurfaceEffect::undeclared};
    // Authored names exactly as the TED declares them, plus the logical VFS
    // path each one is looked up under.  The suffix an authored name carries is
    // not necessarily the shipped one, so resolution stays the caller's job
    // through the asset layer's own probe.
    std::optional<std::string> primary_texture;
    std::optional<std::string> secondary_texture;
    // Cells in the heightfield that carry this slot.  A slot with no cells is
    // still reported: an unused declared slot is not the same as an absent one.
    std::uint64_t cells{};
};

struct Mesh final {
    assets::Source source;
    std::uint32_t chunk_cells{};
    std::uint32_t chunks_x{};
    std::uint32_t chunks_y{};
    std::uint32_t grid_width{};
    std::uint32_t grid_height{};
    float cell_spacing{};
    float height_scale{};
    std::vector<Chunk> chunks;
    std::vector<MaterialSlot> slots;
    std::uint64_t vertex_count{};
    std::uint64_t triangle_count{};
    // Source-basis bounds over every chunk.
    assets::Vec3f bounds_min{};
    assets::Vec3f bounds_max{};
    std::vector<assets::Notice> notices;
};

namespace diagnostic_codes {
inline constexpr std::string_view no_terrain = "EAWR-TERRAIN-0001";
inline constexpr std::string_view invalid_options = "EAWR-TERRAIN-0002";
inline constexpr std::string_view invalid_terrain = "EAWR-TERRAIN-0003";
inline constexpr std::string_view unsupported_surface = "EAWR-TERRAIN-0004";
} // namespace diagnostic_codes

// Builds chunked triangle meshes from a loaded map's semantic terrain view.
// The map is consumed as CPU data; nothing here opens a file or touches a
// graphics API.  A space map, or a structurally retained raw-only map, has no
// terrain and is an explicit diagnostic rather than an empty success.
[[nodiscard]] core::Result<Mesh> build(
    const assets::Map& map, const BuildOptions& options = {});

// Converts one chunk into the asset model shape the renderer already uploads,
// with one submesh per surface. The submesh shader name is the TERRAIN-family
// program its slot selects, so the recorded selector travels with the geometry.
[[nodiscard]] assets::Model chunk_model(const Mesh& mesh, const Chunk& chunk);

// One surface on its own. The renderer binds a single texture per uploaded
// asset, so a consumer that wants each slot's own diffuse texture uploads one
// surface at a time rather than one chunk at a time.
[[nodiscard]] assets::Model surface_model(
    const Mesh& mesh, const Chunk& chunk, const Surface& surface);

// ---- Layer blending (P1-06 #27) ---------------------------------------------
//
// How one slot's diffuse texture is laid over the ground, from the slot's
// 1/257/2/3 descriptor minis (docs/asset-formats.md): 0x07 world units per
// texture repeat, 0x08 rotation about source +Z in radians, 0x09 tilt of the
// projection about its U axis in radians, 0x0a diffuse tint. A missing or
// malformed mini keeps its default. blend_map keeps the authored values.
struct LayerMapping final {
    float tile_size{100.0F};
    float rotation{};
    float tilt{};
    assets::Vec3f tint{1.0F, 1.0F, 1.0F};
};
[[nodiscard]] LayerMapping decode_mapping(const assets::TerrainMaterial& material);

// Texture coordinates in the source basis: u = dot(u_axis, p), v = dot(v_axis, p).
struct TexGen final {
    assets::Vec3f u_axis;
    assets::Vec3f v_axis;
};

// The retail TerrainRenderBump TexU/TexV: rows 0 and 1 of the layer transform
// Scale(1/tile) * Rotate_X(tilt) * Rotate_Z(rotation), in row-vector order, so
// TexU = (cos r, -sin r, 0) / tile and TexV = (sin r cos t, cos r cos t, -sin t) / tile.
// Each diffuse pass dots them with the source position. This holds for every
// authored tilt, negative ones included, and for flat and steep ground alike:
// a positive rotation turns the texture clockwise seen from above (+Z).
[[nodiscard]] TexGen retail_texgen(const LayerMapping& mapping);

// Every grid sample names one slot. Layers are the slots at least one sample
// names, in ascending slot order; sample_layers indexes them row-major. They are
// laid over each other in that order (cell_layers below).
struct BlendLayer final {
    std::uint8_t slot{};
    LayerMapping mapping;
    // Mini 0x12: the texture fills every cell it touches instead of fading out
    // (GND-04 of docs/behaviour/land-ground-layers.md).
    bool fills_cells{};
    // Mini 0x0b: colour of the sun's highlight on the texture (GRL-01 of the same note).
    assets::Vec3f highlight{1.0F, 1.0F, 1.0F};
    std::uint64_t samples{};
};
struct BlendMap final {
    // The layer index of a ground point that is a hole (LWD-24).
    static constexpr std::uint8_t hole_layer = 255;
    std::uint32_t width{};
    std::uint32_t height{};
    float cell_spacing{};
    std::vector<BlendLayer> layers;
    std::vector<std::uint8_t> sample_layers;
};
[[nodiscard]] core::Result<BlendMap> blend_map(const assets::Map& map);

// The ground's unit normal at every grid sample, row-major, source basis: the slope over the eight samples around it, the
// straight neighbours counting twice (GRL-10 of docs/behaviour/land-ground-relief.md); a sample past the map's edge repeats
// the edge. Empty without terrain.
[[nodiscard]] std::vector<assets::Vec3f> corner_normals(const assets::Map& map);

// The ground's height at every grid sample, row-major, source basis. Empty without terrain.
struct GroundHeights final {
    std::uint32_t width{};
    std::uint32_t height{};
    float cell_spacing{};
    std::vector<float> samples;
};
[[nodiscard]] GroundHeights ground_heights(const assets::Map& map);
// Where the shadow of the point `from` falls: the first ground below it along the light, source basis. Empty when the light does not
// come from above, the point lies under the ground, or the shadow leaves the map.
[[nodiscard]] std::optional<assets::Vec3f> shadow_landing(const GroundHeights& ground, const assets::Vec3f& from, const assets::Vec3f& toward_light);

// The ground is drawn in patches of this many cells a side; a cell's layers only
// depend on the cells of its own patch (GND-01).
inline constexpr std::uint32_t patch_cells = 31;

// The layers one cell shows, lowest first (GND-02..GND-05). corners[i] has bit 0
// for the cell's (0, 0) sample, bit 1 for (1, 0), bit 2 for (0, 1) and bit 3 for
// (1, 1): there layer i has weight 1, at the other corners 0, bilinear between.
// Each layer covers the ones below it by its weight. Layers hidden under one that
// covers the whole cell are left out, so corners[0] is always all four.
struct CellLayers final {
    std::array<std::uint8_t, 4> layer{};
    std::array<std::uint8_t, 4> corners{};
    std::uint8_t count{};
};
// `column` and `row` name a cell of a map that blend_map built.
[[nodiscard]] CellLayers cell_layers(const BlendMap& map, std::uint32_t column, std::uint32_t row);
// The same for the ground program's table. A cell with four holes is not drawn, but with multisampling a pixel on its line is
// shaded at a place just inside it. It takes the lowest layer of a drawn neighbour, the one shown on their common line.
[[nodiscard]] CellLayers table_layers(const BlendMap& map, std::uint32_t column, std::uint32_t row);

struct LayerWeight final {
    std::uint8_t layer{};
    float weight{};
};
// What every layer contributes at source (x, y), clamped to the grid and sorted
// by layer; the sum is one. Reference arithmetic for the GPU adapter's blend.
[[nodiscard]] std::vector<LayerWeight> blend_weights(const BlendMap& map, float x, float y);

// ---- Water (P1-06 #27) --------------------------------------------------------
//
// The map-wide plane from the 1/257/0 minis: 0x15 height, 0x16 family (0 none,
// 1 water, 2 lava, 3 ice), 0x1a colour, 0x20 alpha of the cheaper steps,
// 0x1d/0x1e/0x1f the three texture names, 0x17 mirror share, 0x18/0x19 how far
// waves move the two pictures, 0x21/0x22 depth and edge opacity of the soft
// shore (docs/behaviour/land-water-draw.md). Absent when the family is 0 or the header carries none.
struct TextureScroll final { // LWD-05: chunks 7 and 8 beside the header; radians and tiles per second
    float size{150.0F};
    float turn{};
    float speed{0.05F};
    float direction{};
};
struct WaterPlane final {
    std::uint32_t family{};
    float height{};
    assets::Vec3f color{1.0F, 1.0F, 1.0F};
    float alpha{0.5F};
    std::string bump_texture;
    std::string base_texture;
    std::string third_texture;
    float mirror_share{0.5F};
    float mirror_distortion{0.5F};
    float below_distortion{0.5F};
    float fade_depth{10.0F};
    float edge_opacity{};
    std::array<TextureScroll, 2> scrolls{};
};
// Decode the authored header even for family zero: its height places the
// water-type tracks without creating a map-wide water plane.
[[nodiscard]] std::optional<WaterPlane> water_header(const assets::Map& map);
[[nodiscard]] std::optional<WaterPlane> water_plane(const assets::Map& map);
// LWD-02: the opacity of the water where the ground lies `depth` under it.
[[nodiscard]] float water_opacity(const WaterPlane& plane, float depth) noexcept;
// LWD-05: the two rows that turn a source position (x, y, 0, 1) at time 0 into texture coordinates, and the movement per second.
struct ScrollRows final {
    std::array<float, 2> u{};
    std::array<float, 2> v{};
    std::array<float, 2> per_second{};
};
[[nodiscard]] ScrollRows scroll_rows(const TextureScroll& scroll) noexcept;
// LWD-01: the plane on the ground's grid, only the cells with a corner below the water or in a hole; COLOR.a carries LWD-02. No
// mesh when there is no such cell. `visible_only` leaves out the cells whose opacity is 0 at every corner. One mesh per block of
// `block` x `block` cells (at most 128) that has any; blocks share the places and the opacity of their common line.
inline constexpr std::size_t water_block = 128;
inline constexpr std::size_t water_tile = 16;
[[nodiscard]] assets::Model water_model(
    const WaterPlane& plane, const assets::Map& map, bool visible_only = false, std::size_t block = water_block);

// One authored terrain track under 1/257/9 (TT-01 of
// docs/behaviour/foc-river-group-selection.md): group 256 holds 257
// (parameters), 258 (0x07 source-basis control points), 259 (the texture name
// as a bare string, not a mini stream), 260 (0x08 width per point) and 261
// (0x09 opacity per strip line, bank to bank). A track whose point and width
// counts disagree, or that has fewer than two points, is skipped and counted.
struct River final {
    std::string texture;
    std::vector<assets::Vec3f> points;
    std::vector<float> widths;
    std::vector<float> strip;    // chunk 261 mini 0x09
    std::uint32_t mode{};        // group 257 mini 0x01, an editor display setting
    std::uint32_t section{50};   // 0x02: greatest curve length between two cross-sections
    float flow{};                // 0x03: texture turns per second along the track
    float cross_flow{};          // 0x04: the same across it
    float opacity{1.0F};         // 0x05
    float start_opacity{};       // 0x0a, the first cross-section's share
    float end_opacity{};         // 0x0b, the last one's
    float custom_height{};       // 0x0c, river-type tracks only
    float tile_length{};         // 0x0d: curve length of one texture repeat, 0 for one along the whole track
    bool clamp_along{};          // 0x0e
    bool clamp_across{};         // 0x0f
    std::uint32_t type{1};       // 0x10: 0 water, 1 road, 2 river
};
enum class TrackPass { water_decoration, track };
// FoC debug build: only water-type tracks enter water decorations (AU-137/138).
[[nodiscard]] constexpr TrackPass track_pass(const River& river) {
    return river.type == 0 ? TrackPass::water_decoration : TrackPass::track;
}
struct Rivers final {
    std::vector<River> rivers;
    std::uint32_t skipped{};
};
[[nodiscard]] Rivers rivers(const assets::Map& map);

// Every decoded terrain track is visible independently of its draw mode and
// map-wide water family. `track_pass` selects its retail submission pass.
[[nodiscard]] Rivers visible_rivers(const assets::Map& map);

// The track's strip (TT-02..TT-05): a natural cubic spline through the control
// points, cut into cross-sections that are level from bank to bank at the
// ground (or water) height. texcoord[0].x runs along the track and .y 0..1
// across it, the normal is the ground's, and the vertex colour is black with
// the authored opacity in alpha. Empty with fewer than three control points.
// Source basis, like every other terrain model.
[[nodiscard]] assets::Model river_model(const River& river, const assets::Map& map);

// The same strip cut finely enough to follow the ground, with vertex colour red
// = how far the ground around the vertex stands above it, over
// `track_cover_scale`. The surface, texture and opacity stay the same. The
// track material lifts the strip's depth by that much and no more, so it shows
// on its banks but not through the objects that stand in it.
inline constexpr float track_cover_scale = 64.0F;
[[nodiscard]] assets::Model cover_ground(const assets::Model& strip, std::size_t lines, const assets::Map& map);

} // namespace eawr::presentation::terrain
