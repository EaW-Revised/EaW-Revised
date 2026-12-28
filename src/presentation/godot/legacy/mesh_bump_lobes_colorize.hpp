#pragma once

#include "bump_colorize.hpp"
#include "family.hpp"
#include "sky_cube.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>

// The hull effect a mod ships as its own compiled MeshBumpColorize (CEM-32 in docs/behaviour/
// compiled-environment-materials.md). Mod-shipped, not a retail effect: its compiled form was read locally to learn what
// it does, and this adapter is written from that rule in our own words. The program and pass names are project labels;
// scene::compiled_effect_alias chooses them when the mounted file declares the inputs only this effect has. A stock or any
// other MeshBumpColorize keeps bump_colorize.hpp.
//
// Maps: NormalTexture holds the normal in red and green, metal in blue (0 is metal) and polish in alpha (1 is polished).
// Light: the sun, a soft fill from the two light matrices, and sixteen narrow highlights ("lobes") whose directions and
// colours follow from the matrices alone (light_lobes). Drawn is a leaner form with the same look ("What is drawn" under CEM-32):
// - Two lobes that point opposite ways never light one pixel together, so a pair is worked out once, on the side it faces.
// - "All" is the fill plus the sun, and the sun's share depends only on the angle to the sun: a few terms, not a matrix.
// - Light toward N and toward -N share their terms. light_terms() works out everything but the pixel's own part once per
//   lighting change, and the renderer binds the result (reads_light_lobes).
// - What changed almost nothing on the two ships compared is left out: the sheen, the pair along the fill's direction and the
//   pair along the main direction (kept for the sky's highlight). The lobe toward the sun's share never has a strength.
// The full form is kept in tests/presentation/renderer/mesh_bump_lobes_full_form.py, which this one is compared with.
//
// Colour policy (docs/rendering.md): stored values throughout, like bump_colorize.
namespace eawr::presentation::godot_backend::legacy::mesh_bump_lobes_colorize {

inline constexpr std::size_t lobe_count = 16;
// The lobe that points where most of the light comes from; the sky highlight uses its direction too.
inline constexpr std::size_t main_lobe = 2;

using Vec3 = std::array<float, 3>;
using Vec4 = std::array<float, 4>;
using LightMatrices = std::array<std::array<float, 16>, 3>; // red, green, blue; column-major, render axes

struct LightLobes final {
    std::array<Vec4, lobe_count> direction{}; // xyz toward the light, unit length; w the fixed strength
    std::array<Vec4, lobe_count> color{};     // rgb; w the strength that grows with roughness and open surface
};

// eawr_light_terms, one vec4 each. The shader text below reads them by these numbers.
namespace term {
inline constexpr std::size_t fill_constant = 0; // w: what the soft light is lessened by
inline constexpr std::size_t fill_linear = 1;   // by x, y, z; w: the surroundings' tint less one, red, green, blue
inline constexpr std::size_t fill_squared = 4;  // by xy, yz, zx, xx, yy; a unit vector needs no zz
inline constexpr std::size_t sun_share = 9;     // by 1, t and t squared, t the cosine to the sun; w of the first: half its brightness
inline constexpr std::size_t direction = 12;    // the two pairs beside the main direction, its level part, itself
// Colours times strength where the strength is fixed; w is the brightness of rgb.
inline constexpr std::size_t first_side = 16;   // front, back
inline constexpr std::size_t second_side = 18;  // front, back
inline constexpr std::size_t level = 20;
inline constexpr std::size_t axes = 21;         // from above, from below, from +x, from -x, without a strength
inline constexpr std::size_t count = 25;
} // namespace term

namespace detail {

inline constexpr Vec3 luminance_weights{0.2126F, 0.7152F, 0.0722F};

[[nodiscard]] inline float dot(const Vec3& a, const Vec3& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
[[nodiscard]] inline float length(const Vec3& a) noexcept { return std::sqrt(dot(a, a)); }
[[nodiscard]] inline Vec3 mix(const Vec3& a, const float x, const Vec3& b, const float y) noexcept {
    return {a[0] * x + b[0] * y, a[1] * x + b[1] * y, a[2] * x + b[2] * y};
}
[[nodiscard]] inline Vec3 negated(const Vec3& a) noexcept { return {-a[0], -a[1], -a[2]}; }

// The unit vector of `a`, or `fallback` when it is shorter than a thousandth.
[[nodiscard]] inline Vec3 unit_or(const Vec3& a, const Vec3& fallback) noexcept {
    const float size = length(a);
    return size > 0.001F ? Vec3{a[0] / size, a[1] / size, a[2] / size} : fallback;
}

// The light a matrix set gives a surface facing `n`, never negative.
[[nodiscard]] inline Vec3 light_toward(const LightMatrices& matrices, const Vec3& n) noexcept {
    const Vec4 v{n[0], n[1], n[2], 1.0F};
    Vec3 result{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        float sum = 0.0F;
        for (std::size_t column = 0; column < 4; ++column) {
            for (std::size_t row = 0; row < 4; ++row) sum += v[row] * matrices[channel][column * 4 + row] * v[column];
        }
        result[channel] = std::max(sum, 0.0F);
    }
    return result;
}

// Brightness-weighted sum of the matrices' direction terms: it points where the light comes from.
[[nodiscard]] inline Vec3 leaning(const LightMatrices& matrices) noexcept {
    Vec3 result{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        for (std::size_t axis = 0; axis < 3; ++axis) result[axis] += luminance_weights[channel] * matrices[channel][12 + axis];
    }
    return result;
}

// 1 while two directions are well apart, 0 from about 18 degrees: a highlight beside the sun would double it.
[[nodiscard]] inline float apart(const Vec3& a, const Vec3& b) noexcept {
    const float t = std::clamp((dot(a, b) - 0.7F) * 4.0F, 0.0F, 1.0F);
    return 1.0F - t * t * (3.0F - 2.0F * t);
}

} // namespace detail

// The sixteen lobes for a light state. `all` holds every light, `fill` leaves the sun out. The effect works in the original's
// axes, whose +Y is this world's -Z; its fallback direction and its side lobes name that axis.
[[nodiscard]] inline LightLobes light_lobes(const LightMatrices& all, const LightMatrices& fill, const Vec3& toward_sun) noexcept {
    using namespace detail;
    constexpr Vec3 up{0.0F, 1.0F, 0.0F}, down{0.0F, -1.0F, 0.0F};
    constexpr Vec3 source_x{1.0F, 0.0F, 0.0F}, source_y{0.0F, 0.0F, -1.0F};
    const Vec3 sun = unit_or(toward_sun, toward_sun);
    const Vec3 all_lean = leaning(all), fill_lean = leaning(fill);
    const Vec3 key_lean = mix(all_lean, 1.0F, fill_lean, -1.0F);
    const Vec3 leading = unit_or(all_lean, source_y), soft = unit_or(fill_lean, source_y), key = unit_or(key_lean, sun);
    const float all_strength = 2.0F * length(all_lean), fill_strength = 2.0F * length(fill_lean);
    const bool upright = std::fabs(leading[1]) >= 0.99F;
    // A direction square to the main one: level, unless the main one stands upright.
    const Vec3 side = unit_or(upright ? Vec3{0.0F, leading[2], -leading[1]} : Vec3{-leading[2], 0.0F, leading[0]}, source_y);
    const Vec3 level = upright ? source_x : unit_or({leading[0], 0.0F, leading[2]}, source_x);

    LightLobes result;
    std::size_t at = 0;
    const auto add = [&](const Vec3& direction, const Vec3& color, const float strength, const float surround = 0.0F) {
        result.direction[at] = {direction[0], direction[1], direction[2], strength};
        result.color[at] = {color[0], color[1], color[2], surround};
        ++at;
    };
    const auto add_all = [&](const Vec3& direction, const float strength) { add(direction, light_toward(all, direction), strength); };
    add(soft, light_toward(fill, soft), fill_strength);
    add_all(key, 2.0F * length(key_lean) * apart(key, sun));
    add_all(leading, all_strength * apart(leading, sun));
    for (const float along : {-0.5F, 0.5F}) {
        for (const float across : {0.866F, -0.866F}) {
            const Vec3 turned = mix(side, across, leading, along);
            add_all(unit_or(turned, turned), all_strength);
        }
    }
    add_all(level, all_strength);
    add(negated(soft), light_toward(fill, negated(soft)), fill_strength);
    add_all(negated(leading), all_strength);
    const Vec3 above = light_toward(all, up), below = light_toward(all, down);
    add(up, above, 2.0F * dot(above, luminance_weights), 1.0F);
    add(down, below, 2.0F * dot(below, luminance_weights), 1.0F);
    add(source_x, light_toward(all, source_x), 0.0F, 1.0F);
    add(negated(source_x), light_toward(all, negated(source_x)), 0.0F, 1.0F);
    // The effect gives these two sides the light from above and from below.
    add(source_y, above, 0.0F, 1.0F);
    add(negated(source_y), below, 0.0F, 1.0F);
    return result;
}

// What the shader reads of a light state (term), from the lobes above. `all` must be `fill` plus one sun toward
// `toward_sun`, as every light state of the renderer is; `sun_color` is its colour for body light.
[[nodiscard]] inline std::array<Vec4, term::count> light_terms(
    const LightMatrices& all, const LightMatrices& fill, const Vec3& toward_sun, const Vec3& sun_color) noexcept {
    using namespace detail;
    const LightLobes lobes = light_lobes(all, fill, toward_sun);
    const Vec3 sun = unit_or(toward_sun, toward_sun);
    std::array<Vec4, term::count> result{};
    Vec3 surround{}, floor{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const auto& f = fill[channel];
        surround[channel] = all[channel][15];
        floor[channel] = f[15];
        // For a unit vector zz is 1 - xx - yy.
        result[term::fill_constant][channel] = f[15] + f[10];
        for (std::size_t axis = 0; axis < 3; ++axis) result[term::fill_linear + axis][channel] = 2.0F * f[12 + axis];
        result[term::fill_squared][channel] = 2.0F * f[4];
        result[term::fill_squared + 1][channel] = 2.0F * f[9];
        result[term::fill_squared + 2][channel] = 2.0F * f[8];
        result[term::fill_squared + 3][channel] = f[0] - f[10];
        result[term::fill_squared + 4][channel] = f[5] - f[10];
        // The sun's share is the same all round its direction: its squared part is a t^2 + b (1 - t^2).
        float along = 0.0F, trace = 0.0F, linear = 0.0F;
        for (std::size_t column = 0; column < 3; ++column) {
            for (std::size_t row = 0; row < 3; ++row) {
                along += sun[row] * (all[channel][column * 4 + row] - f[column * 4 + row]) * sun[column];
            }
            trace += all[channel][column * 5] - f[column * 5];
            linear += 2.0F * (all[channel][12 + column] - f[12 + column]) * sun[column];
        }
        const float across = 0.5F * (trace - along);
        result[term::sun_share][channel] = all[channel][15] - f[15] + across;
        result[term::sun_share + 1][channel] = linear;
        result[term::sun_share + 2][channel] = along - across;
    }
    result[term::fill_constant][3] = 0.8F * dot(floor, luminance_weights);
    const float surround_brightness = std::max(dot(surround, luminance_weights), 0.001F);
    for (std::size_t channel = 0; channel < 3; ++channel) {
        result[term::fill_linear + channel][3] = surround[channel] / surround_brightness - 1.0F;
    }
    result[term::sun_share][3] = 0.5F * dot(sun_color, luminance_weights);
    const auto direction = [&](const std::size_t at, const std::size_t lobe) {
        const Vec4& from = lobes.direction[lobe];
        result[at] = {from[0], from[1], from[2], 0.0F};
    };
    const auto color = [&](const std::size_t at, const std::size_t lobe, const float strength) {
        const Vec4& from = lobes.color[lobe];
        const Vec3 rgb{from[0] * strength, from[1] * strength, from[2] * strength};
        result[at] = {rgb[0], rgb[1], rgb[2], dot(rgb, luminance_weights)};
    };
    // Lobes 3 to 6 stand around the main direction; 6 is opposite 3 and 4 is opposite 5. Lobe 7 is its level part.
    direction(term::direction, 3);
    direction(term::direction + 1, 5);
    direction(term::direction + 2, 7);
    direction(term::direction + 3, main_lobe);
    color(term::first_side, 3, lobes.direction[3][3]);
    color(term::first_side + 1, 6, lobes.direction[6][3]);
    color(term::second_side, 5, lobes.direction[5][3]);
    color(term::second_side + 1, 4, lobes.direction[4][3]);
    color(term::level, 7, lobes.direction[7][3]);
    for (std::size_t axis = 0; axis < 4; ++axis) color(term::axes + axis, 10 + axis, 1.0F);
    return result;
}

inline constexpr std::string_view shader_head = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, depth_draw_always, depth_test_default, cull_back;

uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D NormalTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D eawr_sky_cube : filter_linear, repeat_disable;
uniform vec3 eawr_emissive = vec3(0.0);
uniform vec3 eawr_diffuse = vec3(1.0);
uniform vec3 eawr_specular = vec3(1.0);
uniform vec3 eawr_colorization = vec3(0.0, 1.0, 0.0);
// WBP-50: negative alpha preserves the uploaded material colour.
instance uniform vec4 eawr_unit_colorization = vec4(0.0, 0.0, 0.0, -1.0);
uniform vec2 eawr_uv_offset = vec2(0.0);
instance uniform vec2 eawr_tread_offset = vec2(0.0);
uniform vec4 eawr_light_terms[25];
uniform vec4 eawr_light_scale = vec4(1.0);
// The unit's own light scale (GodotRenderer::set_light_scale), e.g. the shield flash.
instance uniform vec3 eawr_unit_light_scale = vec3(1.0);
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_light_diffuse = vec3(2.0, 1.88, 1.72);
uniform vec3 eawr_light_specular = vec3(2.0, 1.88, 1.72);
// Read only where a sky cube exists: this effect fades into the sky, not into the map's fog colour.
global uniform vec2 eawr_distance_fog_vals;
varying vec3 eawr_world_position;
varying vec3 eawr_world_normal;
varying vec3 eawr_world_tangent;
varying vec3 eawr_world_binormal;
varying vec3 eawr_projected_position;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}
)GODOT";

// The vertex stage and three small helpers.
inline constexpr std::string_view shader_shared = R"GODOT(
vec3 eawr_unit(vec3 v) {
    return v * inversesqrt(max(dot(v, v), 0.000000000001));
}

float eawr_brightness(vec3 rgb) {
    return dot(rgb, vec3(0.2126, 0.7152, 0.0722));
}

float eawr_fifth(float x) {
    return x * x * x * x * x;
}

void vertex() {
    mat3 model_basis = mat3(MODEL_MATRIX);
    vec3 normal_model = normalize(NORMAL);
    vec3 tangent_model = normalize(TANGENT);
    vec3 binormal_model = CUSTOM0.x * tangent_model + CUSTOM0.y * normal_model
        + CUSTOM0.z * cross(normal_model, tangent_model);
    eawr_world_position = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    eawr_world_normal = eawr_unit(model_basis * normal_model);
    eawr_world_tangent = eawr_unit(model_basis * tangent_model);
    eawr_world_binormal = eawr_unit(model_basis * binormal_model);
    // The fog distance of the original: the projected x and y with its depth from the near plane (distance_fog_source.hpp).
    vec3 eye_position = (MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec4 clip_position = PROJECTION_MATRIX * vec4(eye_position, 1.0);
    eawr_projected_position = vec3(abs(PROJECTION_MATRIX[0][0]) * eye_position.x,
        abs(PROJECTION_MATRIX[1][1]) * eye_position.y,
        (clip_position.w - clip_position.z) * (CLIP_SPACE_FAR < 0.0 ? 0.5 : 1.0));
    UV += eawr_uv_offset;
    UV += eawr_tread_offset;
}
)GODOT";

inline constexpr std::string_view shader_tail = R"GODOT(
// The fill light toward n is even + odd; toward -n it is even - odd.
vec3 eawr_fill_even(vec3 n) {
    return eawr_light_terms[0].rgb + n.x * n.y * eawr_light_terms[4].rgb + n.y * n.z * eawr_light_terms[5].rgb
        + n.z * n.x * eawr_light_terms[6].rgb + n.x * n.x * eawr_light_terms[7].rgb + n.y * n.y * eawr_light_terms[8].rgb;
}

vec3 eawr_fill_odd(vec3 n) {
    return n.x * eawr_light_terms[1].rgb + n.y * eawr_light_terms[2].rgb + n.z * eawr_light_terms[3].rgb;
}

// What the sun adds to the fill, by the cosine between a direction and the sun.
vec3 eawr_sun_share(float t) {
    return eawr_light_terms[9].rgb + t * (eawr_light_terms[10].rgb + t * eawr_light_terms[11].rgb);
}

// Four times the squared cosine between the eye and the half vector, from the cosine between the eye and the light.
float eawr_opening(float along) {
    return max(2.0 + 2.0 * along, 0.000001);
}

// The size of one highlight without the factors all of them share, with one division.
float eawr_peak(float slant, float opening, float facing, float spread, float hidden) {
    float reach = max(facing + slant, 0.0);
    float base = min(reach * reach, opening) * (spread - 1.0) + opening;
    return slant * opening * opening / (base * base * (slant * (1.0 - hidden) + hidden));
}

// How far the mirror colour goes to white.
float eawr_edge(float opening) {
    return eawr_fifth(1.0 - 0.5 * sqrt(opening));
}

// Two opposite highlights, of which a pixel sees at most one: rgb its light, w the part that gains from a grazing angle.
vec4 eawr_pair(float slant, float along, vec4 front, vec4 back, float facing, float spread, float hidden) {
    float turn = slant < 0.0 ? -1.0 : 1.0;
    vec4 color = slant < 0.0 ? back : front;
    float opening = eawr_opening(along * turn);
    float size = eawr_peak(slant * turn, opening, facing, spread, hidden);
    return size * vec4(color.rgb, color.w * eawr_edge(opening));
}

// The four lobes around the main direction, which are two pairs, and the one along its level part.
vec4 eawr_side_pairs(vec3 normal, vec3 to_eye, float facing, float spread, float hidden) {
    return eawr_pair(dot(normal, eawr_light_terms[12].xyz), dot(to_eye, eawr_light_terms[12].xyz),
            eawr_light_terms[16], eawr_light_terms[17], facing, spread, hidden)
        + eawr_pair(dot(normal, eawr_light_terms[13].xyz), dot(to_eye, eawr_light_terms[13].xyz),
            eawr_light_terms[18], eawr_light_terms[19], facing, spread, hidden)
        + eawr_pair(dot(normal, eawr_light_terms[14].xyz), dot(to_eye, eawr_light_terms[14].xyz),
            eawr_light_terms[20], vec4(0.0), facing, spread, hidden);
}

void fragment() {
    vec4 base = texture(BaseTexture, UV);
    vec4 map = texture(NormalTexture, UV);
    vec3 colorization = eawr_unit_colorization.a < 0.0 ? eawr_colorization : eawr_unit_colorization.rgb;
    vec3 scale = eawr_light_scale.rgb * eawr_unit_light_scale;
    vec3 paint = mix(base.rgb, colorization * base.rgb, base.a) * eawr_diffuse;

    // The surface: its normal, how metallic and how rough it is, and how strongly it bends at this pixel.
    vec3 face = eawr_unit(eawr_world_normal);
    vec2 slope = 2.0 * map.xy - vec2(1.0);
    float rise = sqrt(clamp(1.0 - dot(slope, slope), 0.0, 1.0));
    vec3 normal = eawr_unit(slope.x * eawr_world_tangent + slope.y * eawr_world_binormal + rise * face);
    float metal = 1.0 - map.z;
    float matte = max(1.0 - map.w, 0.04);
    vec3 step_x = dFdx(normal);
    vec3 step_y = dFdy(normal);
    float bend_x = dot(step_x, step_x);
    float bend_y = dot(step_y, step_y);
    float bend = min(sqrt(bend_x) + sqrt(bend_y), 1.0);
    // Bending widens the highlights, so a small far hull does not sparkle.
    float width = min(matte * matte + 0.18 * min(bend_x + bend_y, 1.0), 1.0);
    float rough = sqrt(width);
    float open_surface = 1.0 - 0.375 * bend;
    float upright = clamp(dot(face, normal), 0.0, 1.0);
    float half_metal = 0.5 * metal;
    vec3 body = map.z * paint;
    vec3 bare = 0.04 * map.z * eawr_specular + metal * paint;

    vec3 to_eye = eawr_unit(CAMERA_POSITION_WORLD - eawr_world_position);
    float facing = dot(normal, to_eye);
    float seen = max(facing, 0.0001);
    float unseen = 1.0 - seen;
    float toward_sun = dot(normal, eawr_light_direction);
    float eye_sun = dot(to_eye, eawr_light_direction);

    // Soft light.
    vec3 fill_even = eawr_fill_even(normal);
    vec3 fill_odd = eawr_fill_odd(normal);
    vec3 shade_floor = vec3(eawr_light_terms[0].w);
    vec3 own_light = max(fill_even + fill_odd + eawr_sun_share(toward_sun), vec3(0.0));
    vec3 soft = 2.0 * mix(open_surface * upright, 1.0, half_metal) * max(fill_even + fill_odd - shade_floor, vec3(0.0))
        + 0.08 * max(fill_even - fill_odd - shade_floor, vec3(0.0));

    // The shape every highlight shares.
    float hidden = 0.125 * (rough + 1.0) * (rough + 1.0);
    float spread = width * width;
    float held_eye = max(facing, 0.05);
    float shared_size = spread / (6.2831853 * (held_eye * (1.0 - hidden) + hidden));

    // The sun, or on its far side the light opposite it, coloured by the surface's own light.
    float turn = toward_sun < 0.0 ? -1.0 : 1.0;
    float opening = eawr_opening(eye_sun * turn);
    float size = eawr_peak(toward_sun * turn, opening, facing, spread, hidden);
    float sun_size = toward_sun < 0.0 ? 0.0 : shared_size * size;
    float opposite = toward_sun < 0.0 ? eawr_light_terms[9].w * size : 0.0;
    vec4 lobes = opposite * vec4(own_light, eawr_brightness(own_light) * eawr_edge(opening));
    lobes += eawr_side_pairs(normal, to_eye, facing, spread, hidden);
    // The three axes. Up and down have a strength of their own, twice their brightness; all gain with roughness.
    vec4 upright_pair = eawr_pair(normal.y, to_eye.y, eawr_light_terms[21], eawr_light_terms[22], facing, spread, hidden);
    float upright_strength = normal.y < 0.0 ? eawr_light_terms[22].w : eawr_light_terms[21].w;
    lobes += 2.0 * upright_strength * upright_pair;
    lobes += rough * open_surface * (upright_pair
        + eawr_pair(normal.x, to_eye.x, eawr_light_terms[23], eawr_light_terms[24], facing, spread, hidden)
        + eawr_pair(-normal.z, -to_eye.z, eawr_light_terms[21], eawr_light_terms[22], facing, spread, hidden));

    // What the surface mirrors of its surroundings: the fill and the sun's share, or the sky where a sky cube exists.
    vec3 mirrored = 2.0 * facing * normal - to_eye;
    vec3 mirrored_mean = eawr_unit(mix(mirrored, face, width));
    vec3 fill_around = eawr_fill_even(mirrored_mean) + eawr_fill_odd(mirrored_mean);
    vec3 sun_around = eawr_sun_share(dot(mirrored_mean, eawr_light_direction));
    vec3 around = 2.0 * fill_around + (1.0 - width + map.w) * sun_around;
    vec3 sky_behind = vec3(0.0);
    // Without a rendered cube the sampler holds one black texel per face, three wide.
    if (textureSize(eawr_sky_cube, 0).x > 3) {
        vec3 sky = textureLod(eawr_sky_cube, eawr_sky_cube_uv(mirrored), 0.0).rgb;
        float sky_brightness = eawr_brightness(sky);
        vec3 main_direction = eawr_light_terms[15].xyz;
        vec3 main_sky = textureLod(eawr_sky_cube, eawr_sky_cube_uv(main_direction), 0.0).rgb;
        if (sky_brightness > 0.001) {
            around += clamp(4.0 * sky_brightness, 0.0, 1.0) * (sky - fill_around - (1.0 - width) * sun_around);
            if (eawr_brightness(main_sky) > 0.001) {
                float main_share = 1.0 - smoothstep(0.7, 0.95, dot(main_direction, eawr_light_direction));
                lobes += main_share * eawr_pair(dot(normal, main_direction), dot(to_eye, main_direction),
                    vec4(main_sky, eawr_brightness(main_sky)), vec4(0.0), facing, spread, hidden);
            }
        }
        sky_behind = textureLod(eawr_sky_cube, eawr_sky_cube_uv(-to_eye), 0.0).rgb;
    }
    float falloff = 1.0 - rough;
    float bias = min(falloff * falloff, exp2(-9.28 * seen)) * falloff + 0.0425 - 0.0275 * rough;
    float share = 1.04 - 1.04 * bias - 0.572 * rough;
    float share_edge = clamp(1.04 * bias + 0.022 * rough - 0.04, 0.0, 1.0);
    // Metal gets back part of what a rough surface scatters twice.
    float again = half_metal * falloff * falloff * max(1.0 - share - share_edge, 0.0);
    vec3 gleam = max(around, vec3(0.0)) * (bare * (share + again) + vec3(share_edge + 0.047619 * again));
    vec3 surround_tint = vec3(eawr_light_terms[1].w, eawr_light_terms[2].w, eawr_light_terms[3].w);
    gleam += shared_size * (bare * lobes.rgb * (vec3(1.0) + 0.5 * unseen * unseen * surround_tint)
        + lobes.w * (vec3(1.0) - bare));

    // The sun: a wrapped, roughness-aware body light and one highlight. The body light reaches a little past the shadow line,
    // so its edge is always the sun's own, never that of the light opposite it.
    vec3 sun_mirror = bare + eawr_edge(eawr_opening(eye_sun)) * (vec3(1.0) - bare);
    float wrapped = clamp(toward_sun * 0.869565 + 0.130435, 0.0, 1.0);
    float return_light = (1.0 + eye_sun) * rough - 0.5;
    float sun_body = 2.0 * wrapped * (1.0 + return_light * eawr_fifth(unseen))
        * (1.0 + return_light * eawr_fifth(1.0 - wrapped));

    // Hollows mirror less. The last soft part, between bright surfaces, takes the surface's own light.
    float open_mirror = clamp(pow(upright + seen, exp2(-16.0 * rough - 1.0)) + mix(upright, 1.0, half_metal) - 1.0,
        0.0, 1.0) * (1.0 - 0.75 * bend);
    vec3 stored_rgb = body * (scale * (soft + sun_body * eawr_light_diffuse * (vec3(1.0) - sun_mirror))
            + own_light * paint * (vec3(0.28) + 0.1 * paint))
        + open_mirror * (gleam + sun_size * scale * eawr_light_specular * sun_mirror) + eawr_emissive;
    if (eawr_brightness(sky_behind) > 0.001) {
        stored_rgb = mix(sky_behind, stored_rgb,
            clamp(eawr_distance_fog_vals.x * length(eawr_projected_position) + eawr_distance_fog_vals.y, 0.0, 1.0));
    }
    // The original writes to an 8-bit target before anything darkens it.
    ALBEDO = eawr_stored_albedo(clamp(stored_rgb, 0.0, 1.0));
}
)GODOT";

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    static const std::string source = std::string(shader_head) + std::string(sky_cube::glsl_lookup)
        + std::string(shader_shared) + std::string(shader_tail);
    return pass == RenderPass::opaque ? std::string_view(source) : std::string_view{};
}

// An unset NormalTexture reads opaque black, as in every stage from ps_2_0 on (UMT-03).
using bump_colorize::binding_problem;
using bump_colorize::sampled_textures;
using bump_colorize::uniforms;

inline constexpr Family family{
    .program = "MeshBumpLobesColorize.fx",
    .technique = "sph_t2",
    .pass_name = "p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .reads_sky_cube = true,
    .reads_light_lobes = true,
    .binding_textures = sampled_textures,
    .authored_binormals = true,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_bump_lobes_colorize
