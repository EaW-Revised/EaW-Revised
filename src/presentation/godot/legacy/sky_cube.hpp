#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

// The scene's sky cube (#8643; CEM-23): the background of a land map rendered once from the origin into six square
// faces, which the reflective hull effects (mesh_bump_reflect_colorize.hpp) sample with the world-space reflection
// vector. Retail evidence (debug build): the cube has 128 texels per face edge, is rendered from the origin with the
// sky dome models and the sky background colour, and is installed as the current sky cube during a land frame only;
// the space mode renders no installed cube, so a space scene samples nothing and the reflection term is zero there.
//
// Storage. The six faces live in one 3 x 2 atlas texture (face i at column i % 3, row i / 3), so the adapter samples
// one plain 2D texture and its orientation is fixed by this file's own basis table, not by an engine cube-face
// convention. Each face is a 90 degree perspective render looking along `forward` with `up` as the image's up
// direction; its image right is forward x up. A direction d on that face lands at
//   u = dot(d, right) / dot(d, forward), v = dot(d, up) / dot(d, forward)   (both in [-1, 1]),
// column = (u + 1) / 2 and row = (1 - v) / 2 of the face image (row 0 is the top). The adapter's GLSL repeats exactly
// this arithmetic; the reference below is what the tests hold it to.
namespace eawr::presentation::godot_backend::legacy::sky_cube {

inline constexpr std::int32_t face_edge = 128;      // texels per face edge (retail: debug build)
inline constexpr std::int32_t atlas_columns = 3;
inline constexpr std::int32_t atlas_rows = 2;
inline constexpr std::int32_t atlas_width = face_edge * atlas_columns;
inline constexpr std::int32_t atlas_height = face_edge * atlas_rows;

using Vec3 = std::array<float, 3>;

struct Face final {
    Vec3 forward;
    Vec3 up;
};

// Face order +X, -X, +Y, -Y, +Z, -Z in the render world. `up` is +Y except on the two vertical faces.
inline constexpr std::array<Face, 6> faces{{
    {{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}},
    {{-1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}},
    {{0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}},
    {{0.0F, -1.0F, 0.0F}, {0.0F, 0.0F, -1.0F}},
    {{0.0F, 0.0F, 1.0F}, {0.0F, 1.0F, 0.0F}},
    {{0.0F, 0.0F, -1.0F}, {0.0F, 1.0F, 0.0F}},
}};

[[nodiscard]] constexpr Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

[[nodiscard]] constexpr float dot(const Vec3& a, const Vec3& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// The image's right direction of a face.
[[nodiscard]] constexpr Vec3 right_of(const Face& face) noexcept { return cross(face.forward, face.up); }

struct Sample final {
    std::size_t face{};
    float u{};  // image column fraction in [0, 1], left to right
    float v{};  // image row fraction in [0, 1], top to bottom
};

// The face a direction (any length, not zero) hits and where on its image.
[[nodiscard]] inline Sample locate(const Vec3& direction) noexcept {
    const float ax = std::fabs(direction[0]);
    const float ay = std::fabs(direction[1]);
    const float az = std::fabs(direction[2]);
    std::size_t index = 0;
    if (ax >= ay && ax >= az) index = direction[0] >= 0.0F ? 0U : 1U;
    else if (ay >= az) index = direction[1] >= 0.0F ? 2U : 3U;
    else index = direction[2] >= 0.0F ? 4U : 5U;
    const Face& face = faces[index];
    const float inverse = 1.0F / dot(direction, face.forward);
    const float u = dot(direction, right_of(face)) * inverse;
    const float v = dot(direction, face.up) * inverse;
    return {index, 0.5F * u + 0.5F, 0.5F - 0.5F * v};
}

// The atlas texel a face image pixel (column x, row y) is stored at.
[[nodiscard]] constexpr std::array<std::int32_t, 2> atlas_texel(
    const std::size_t face, const std::int32_t x, const std::int32_t y) noexcept {
    return {static_cast<std::int32_t>(face % atlas_columns) * face_edge + x,
        static_cast<std::int32_t>(face / atlas_columns) * face_edge + y};
}

// GLSL for the adapter: the same arithmetic as locate(), returning the atlas UV. The face image is sampled at least half a
// texel inside its tile so linear filtering never reads a neighbouring face.
inline constexpr std::string_view glsl_lookup = R"GODOT(
vec2 eawr_sky_cube_uv(vec3 d) {
    vec3 a = abs(d);
    vec3 forward = vec3(0.0, 0.0, 1.0);
    vec3 up = vec3(0.0, 1.0, 0.0);
    float face = 4.0;
    if (a.x >= a.y && a.x >= a.z) {
        forward = vec3(d.x >= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
        face = d.x >= 0.0 ? 0.0 : 1.0;
    } else if (a.y >= a.z) {
        forward = vec3(0.0, d.y >= 0.0 ? 1.0 : -1.0, 0.0);
        up = vec3(0.0, 0.0, d.y >= 0.0 ? 1.0 : -1.0);
        face = d.y >= 0.0 ? 2.0 : 3.0;
    } else {
        forward = vec3(0.0, 0.0, d.z >= 0.0 ? 1.0 : -1.0);
        face = d.z >= 0.0 ? 4.0 : 5.0;
    }
    vec3 right = cross(forward, up);
    float inverse_depth = 1.0 / dot(d, forward);
    vec2 tile = vec2(0.5 + 0.5 * dot(d, right) * inverse_depth, 0.5 - 0.5 * dot(d, up) * inverse_depth);
    tile = clamp(tile, vec2(0.5 / 128.0), vec2(1.0 - 0.5 / 128.0));
    return (vec2(mod(face, 3.0), floor(face / 3.0)) + tile) / vec2(3.0, 2.0);
}
)GODOT";

} // namespace eawr::presentation::godot_backend::legacy::sky_cube
