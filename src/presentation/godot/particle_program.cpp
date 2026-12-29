// Engine-free: the Godot spatial programs for particle plans, so a contract test builds them through the real function.
#include "particle_program.hpp"

#include "depth_band_source.hpp"

#include <string_view>

namespace eawr::presentation::godot_backend {
namespace {
// Clean-room Godot spatial programs, one per blend policy. Each reproduces the
// render state of the public engine effect the legacy selector names (see
// particles::legacy_blend_selectors): the colour is texel times vertex colour,
// and the blend equation, depth write and depth test come from that effect's
// active technique. They are unshaded because the Prim* particle effects apply
// no lighting. `%DEPTH_TEST%` is replaced by the per-emitter noDepthTest flag.
constexpr std::string_view additive_program = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, blend_add, depth_draw_never%DEPTH_TEST%;
uniform sampler2D eawr_particle_texture : filter_linear_mipmap, repeat_disable;
void fragment() {
    vec4 pixel = texture(eawr_particle_texture, UV) * COLOR;
    // SrcBlend ONE, DestBlend ONE: Godot's additive mode scales the source by
    // ALPHA, so a unit alpha reproduces the effect's ONE/ONE equation.
    ALBEDO = pixel.rgb;
    ALPHA = 1.0;
}
)GODOT";

constexpr std::string_view alpha_program = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never%DEPTH_TEST%;
uniform sampler2D eawr_particle_texture : filter_linear_mipmap, repeat_disable;
void fragment() {
    vec4 pixel = texture(eawr_particle_texture, UV) * COLOR;
    ALBEDO = pixel.rgb;
    ALPHA = pixel.a;
}
)GODOT";

constexpr std::string_view modulate_program = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mul, depth_draw_never%DEPTH_TEST%;
uniform sampler2D eawr_particle_texture : filter_linear_mipmap, repeat_disable;
void fragment() {
    // SrcBlend ZERO, DestBlend SRCCOLOR: destination times source colour.
    vec4 pixel = texture(eawr_particle_texture, UV) * COLOR;
    ALBEDO = pixel.rgb;
    ALPHA = 1.0;
}
)GODOT";

constexpr std::string_view opaque_program = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_opaque%DEPTH_TEST%;
uniform sampler2D eawr_particle_texture : filter_linear_mipmap, repeat_disable;
void fragment() {
    ALBEDO = (texture(eawr_particle_texture, UV) * COLOR).rgb;
}
)GODOT";

constexpr std::string_view heat_program = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never%DEPTH_TEST%;
uniform sampler2D eawr_particle_texture : filter_linear_mipmap, repeat_disable;
uniform sampler2D eawr_scene : hint_screen_texture, filter_linear, repeat_disable;
void fragment() {
    // The texture's red/green channels are a signed screen-space offset and its
    // alpha, scaled by vertex alpha, attenuates it; the pixel is replaced by
    // the offset scene sample with blending disabled (PrimHeat technique t2).
    vec4 texel = texture(eawr_particle_texture, UV);
    vec2 distort = 2.0 * (texel.xy - vec2(0.5));
    float attenuation = texel.a * COLOR.a;
    ALBEDO = texture(eawr_scene, SCREEN_UV + attenuation * %HEAT_DISTORTION% * distort).rgb;
    // The screen copy predates the transparent pass, so the distorted sample
    // is weighted by the mask instead of replacing the whole quad; outside the
    // mask the transparents already drawn stay untouched.
    ALPHA = clamp(attenuation, 0.0, 1.0);
}
)GODOT";

// PrimParticleBumpAlpha t2, the technique retail selects at Highest (FoC
// shader source). With bump support the engine replaces each vertex's colour
// RGB by the particle's tangent, so the authored colour keys reach only alpha.
// The vertex stage evaluates SPH_LIGHT_FILL once at the camera-facing normal
// (a vs_1_1 colour, so clamped to [0, 1]); per pixel, with n the normal map
// in the camera-facing tangent frame, RGB = 2 base (saturate(n.L) light-0
// diffuse + fill) + light-0 specular saturate(n.H)^5 normal.a and alpha is
// vertex alpha times base alpha. Arithmetic runs on stored texel values, as
// the legacy mesh adapters do.
constexpr std::string_view bump_alpha_program = R"GODOT(
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never%DEPTH_TEST%;
uniform sampler2D eawr_particle_texture : filter_linear_mipmap, repeat_disable;
uniform sampler2D eawr_particle_normal : filter_linear_mipmap, repeat_disable;
uniform bool eawr_particle_has_normal = false;
// Light 0 toward the light in the render (Y-up) world basis, its colours, and
// the SPH_LIGHT_FILL matrices in the render basis.
uniform vec3 eawr_particle_light = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_particle_light_diffuse = vec3(2.0, 1.88, 1.72);
uniform vec3 eawr_particle_light_specular = vec3(2.0, 1.88, 1.72);
uniform mat4 eawr_particle_fill_r;
uniform mat4 eawr_particle_fill_g;
uniform mat4 eawr_particle_fill_b;
void fragment() {
    vec4 base = texture(eawr_particle_texture, UV);
    // Tangent frame of the quad from view-space and UV derivatives, so no
    // tangent stream is needed; the face normal points at the camera.
    vec3 dp1 = dFdx(VERTEX);
    vec3 dp2 = dFdy(VERTEX);
    vec2 duv1 = dFdx(UV);
    vec2 duv2 = dFdy(UV);
    vec3 face = normalize(cross(dp1, dp2));
    if (face.z < 0.0) face = -face;
    vec3 normal = face;
    float gloss = 0.0;
    if (eawr_particle_has_normal) {
        vec3 dp2perp = cross(dp2, face);
        vec3 dp1perp = cross(face, dp1);
        vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
        vec3 bitangent = dp2perp * duv1.y + dp1perp * duv2.y;
        // 1e-20 as its bits: the engine writes a decimal constant with 14 places, so 1e-20 would reach the card as zero.
        float scale = inversesqrt(max(max(dot(tangent, tangent), dot(bitangent, bitangent)), uintBitsToFloat(0x1e3ce508u)));
        vec4 normal_texel = texture(eawr_particle_normal, UV);
        vec3 texel = normal_texel.xyz * 2.0 - 1.0;
        // Texture v grows downward while the map's green axis points up.
        normal = normalize(texel.x * tangent * scale - texel.y * bitangent * scale + texel.z * face);
        gloss = normal_texel.a;
    }
    vec3 light = normalize((VIEW_MATRIX * vec4(eawr_particle_light, 0.0)).xyz);
    vec3 half_vector = normalize(VIEW + light);
    float n_dot_l = clamp(dot(normal, light), 0.0, 1.0);
    float n_dot_h = clamp(dot(normal, half_vector), 0.0, 1.0);
    // The camera-facing normal in world space: the view basis Z axis.
    vec4 facing = vec4(normalize(INV_VIEW_MATRIX[2].xyz), 1.0);
    vec3 fill = clamp(vec3(dot(facing, eawr_particle_fill_r * facing),
        dot(facing, eawr_particle_fill_g * facing), dot(facing, eawr_particle_fill_b * facing)), 0.0, 1.0);
    vec3 specular = eawr_particle_light_specular * pow(n_dot_h, 5.0) * gloss;
    ALBEDO = min(2.0 * base.rgb * (n_dot_l * eawr_particle_light_diffuse + fill) + specular, vec3(1.0));
    ALPHA = base.a * COLOR.a;
}
)GODOT";

} // namespace

std::string particle_program_source(const particles::EmitterRenderPlan& plan, const bool fog, const float heat_distortion_amount) {
    std::string_view base;
    switch (plan.blend) {
    case particles::Blend::opaque: base = opaque_program; break;
    case particles::Blend::additive: base = additive_program; break;
    case particles::Blend::alpha: base = alpha_program; break;
    case particles::Blend::modulate: base = modulate_program; break;
    case particles::Blend::heat_distortion: base = heat_program; break;
    case particles::Blend::bump_alpha: base = bump_alpha_program; break;
    }
    std::string source(base);
    if (plan.nearest_mip_sampling) {
        // BP-06. Keep bilinear filtering inside the chosen level. The project sampler otherwise
        // blends in the narrow, bright centre of the adjacent level on small laser pills.
        constexpr std::string_view sample = "texture(eawr_particle_texture, UV)";
        const auto at = source.find(sample);
        if (plan.blend != particles::Blend::additive || plan.base_level_sampling || at == std::string::npos) return {};
        source.replace(at, sample.size(), "textureLod(eawr_particle_texture, UV, round(textureQueryLod(eawr_particle_texture, UV).x))");
    }
    // A galaxy backdrop kite sprite is a quad about one pixel wide and tens of pixels long (the shooting stars): the texture cell
    // spans that sub-pixel width, so a mip chain picks a level that averages the whole cell and the streak draws at about a
    // third of its colour. The retail stills keep the authored colour (head peak 184-223 of 255 at 1920x1080), so the base level
    // is sampled. Only the backdrop path sets the flag; tactical kites are unverified and keep the mip chain
    // (docs/rendering.md "Kite sprite sampling").
    if (plan.base_level_sampling) {
        constexpr std::string_view mip = "filter_linear_mipmap";
        for (std::size_t at = source.find(mip); at != std::string::npos; at = source.find(mip, at))
            source.replace(at, mip.size(), "filter_linear");
    }
    if (plan.repeat_sampling) {
        const std::size_t sampler = source.find("uniform sampler2D eawr_particle_texture");
        if (sampler == std::string::npos) return {};
        constexpr std::string_view clamp = "repeat_disable";
        const std::size_t at = source.find(clamp, sampler);
        if (at == std::string::npos) return {};
        source.replace(at, clamp.size(), "repeat_enable");
    }
    constexpr std::string_view marker = "%DEPTH_TEST%";
    const std::size_t position = source.find(marker);
    if (position == std::string::npos) return {};
    source.replace(position, marker.size(), plan.depth_test ? "" : ", depth_test_disabled");
    constexpr std::string_view heat_marker = "%HEAT_DISTORTION%";
    if (const std::size_t heat = source.find(heat_marker); heat != std::string::npos) {
        source.replace(heat, heat_marker.size(), std::to_string(heat_distortion_amount));
    }
    if (fog && plan.blend != particles::Blend::heat_distortion) {
        constexpr std::string_view fog_source = R"GODOT(
uniform sampler2D eawr_fog_texture : filter_nearest, repeat_disable;
uniform vec2 eawr_fog_origin = vec2(0.0);
uniform vec2 eawr_fog_extent = vec2(1.0);
uniform vec2 eawr_fog_size = vec2(1.0);
uniform bool eawr_fog_bound = false;
varying vec3 eawr_particle_world;
void vertex() {
    eawr_particle_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
}
float eawr_particle_fog() {
    vec2 source_xy = vec2(eawr_particle_world.x, -eawr_particle_world.z);
    vec2 cell = (source_xy - eawr_fog_origin) / eawr_fog_extent;
    if (!eawr_fog_bound || cell.x < 0.0 || cell.y < 0.0 || cell.x >= 1.0 || cell.y >= 1.0) return 0.0;
    vec2 texel = min(floor(cell * eawr_fog_size), eawr_fog_size - vec2(1.0));
    return texture(eawr_fog_texture, (texel + vec2(0.5)) / eawr_fog_size).r;
}
)GODOT";
        const std::size_t fragment = source.find("void fragment()");
        const std::size_t fragment_end = source.rfind("\n}");
        if (fragment == std::string::npos || fragment_end == std::string::npos
            || fragment_end <= fragment) return {};
        source.insert(fragment_end, "\n    ALBEDO *= eawr_particle_fog();");
        source.insert(fragment, fog_source);
    }
    if (plan.depth_scale != 1.0F) return depth_band_source::banded(source, plan.depth_scale).value_or(std::string{});
    return source;
}

} // namespace eawr::presentation::godot_backend
