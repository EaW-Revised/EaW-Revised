#pragma once

#include "eawr/presentation/terrain/ground_marks.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// The drawable geometry of the land ground marks (LGM-17..LGM-24 in docs/behaviour/land-ground-marks.md, legacy #11893):
// the strip a unit track lays on the ground and the polygons of a decal clipped to the terrain's cells. Engine-free and
// presentation only, in the source basis (X right, Y forward, Z up), like the model it reads.
namespace eawr::presentation::terrain {

// The ground the marks lie on. The grid is the terrain's samples: sample (column, row) lies at (column, row) times
// `spacing` from the origin, and each cell is split into the triangles (x, y) (x + 1, y) (x + 1, y + 1) and
// (x, y) (x + 1, y + 1) (x, y + 1). `height` and `normal` give the ground under any point.
struct MarkTerrain {
    MarkTerrain() = default;
    MarkTerrain(const MarkTerrain&) = default;
    MarkTerrain& operator=(const MarkTerrain&) = default;
    virtual ~MarkTerrain() = default;

    std::uint32_t columns{};  // samples per row
    std::uint32_t rows{};     // sample rows
    float spacing{1.0F};
    [[nodiscard]] virtual float sample_height(std::uint32_t column, std::uint32_t row) const = 0;
    [[nodiscard]] virtual std::array<float, 3> sample_normal(std::uint32_t column, std::uint32_t row) const = 0;
    [[nodiscard]] virtual float height(float x, float y) const = 0;
    [[nodiscard]] virtual std::array<float, 3> normal(float x, float y) const = 0;
};

// One vertex of a mark: `tangent` is the direction the bump rule reads (LGM-23), `alpha` the vertex opacity.
struct MarkVertex final {
    std::array<float, 3> position{};
    std::array<float, 3> normal{0.0F, 0.0F, 1.0F};
    std::array<float, 3> tangent{1.0F, 0.0F, 0.0F};
    std::array<float, 2> uv{};
    float alpha{1.0F};
};

// Triangles over `vertices`, three indices each.
struct MarkMesh final {
    std::vector<MarkVertex> vertices;
    std::vector<std::uint32_t> indices;
};

// LGM-18..20: the strip of a track: nothing below three points; otherwise one quad per cross section and segment, four
// vertices each, with the original's corner sections, texture coordinates and per-point opacity.
[[nodiscard]] MarkMesh build_track(const GroundTrack& track, const MarkTerrain& ground);

// LGM-21/22: a decal clipped to the cells under its rectangle, 1 unit above the ground, with its slot of the decal atlas
// as texture coordinates. Vertex alpha is 1; the caller sets the opacity of the frame (decal_colour).
[[nodiscard]] MarkMesh build_decal(const GroundDecal& decal, const MarkTerrain& ground);

// LGM-22: the vertex colour of a decal of `render_mode` at `opacity` (red, green, blue, alpha); for DECAL_BUMP_ALPHA the
// colour channels carry the tangent instead (LGM-23) and only alpha is meaningful here.
[[nodiscard]] std::array<float, 4> decal_colour(std::int32_t render_mode, float opacity) noexcept;

// LGM-24: decals are drawn by render mode, lowest first, and in placement order within a mode. Indices into `decals`.
[[nodiscard]] std::vector<std::size_t> decal_draw_order(std::span<const GroundDecal> decals);

// LGM-24: a DECAL_BUMP_ALPHA decal is drawn only at shader detail 3 and up; every other decal at any detail.
[[nodiscard]] bool decal_drawn(std::int32_t render_mode, std::int32_t shader_detail) noexcept;

// LGM-23: the source colour a DECAL_BUMP_ALPHA mark writes, for a texel (normal map in RGB, mask in alpha, each 0..1),
// the vertex's tangent and ground normal, the direction toward the sun and its diffuse colour, and the vertex alpha. The
// ground under it becomes twice this colour times itself, so 0.5 leaves it as it was.
[[nodiscard]] std::array<float, 3> bump_mark_colour(const std::array<float, 4>& texel, const std::array<float, 3>& tangent,
                                                    const std::array<float, 3>& normal,
                                                    const std::array<float, 3>& toward_light,
                                                    const std::array<float, 3>& light_diffuse, float vertex_alpha) noexcept;

} // namespace eawr::presentation::terrain
