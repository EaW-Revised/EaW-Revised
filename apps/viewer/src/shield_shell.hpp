#pragma once

// The DEFEND shield shell (#427, docs/behaviour/battle-presentation.md BP-22 to BP-24): a
// ship's SHIELD sub-object drawn with its MeshShield.fx material while its DEFEND ability runs.

#include "eawr/assets/assets.hpp"
#include "eawr/assets/effect_name.hpp"
#include "legacy/mesh_shield.hpp"
#include "legacy/missing_effect.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/scene/mesh_levels.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend {

// Clean-room modern_spatial adapter for MeshShield.fx t0/t0_p0 (the public FoC shader source,
// Shield.fxh distort_ps_main and MeshShield.fx sph_vs_main). Per vertex: three UV sets scaled
// from the authored UV and scrolled along v by the effect clock (m_time), and the diffuse
// vertex colour x saturate(N.z + EdgeBrightness) x Color, where N is the normal in the mesh's own space, which the
// upload carries in CUSTOM0 (a bone may turn the mesh), and source +Z is render +Y (the (x, y, z) -> (x, z, -y) upload conversion). The source feeds
// TEXCOORD1 from DistortUV* and TEXCOORD2 from WaveUV*, and the pixel shader samples the
// distortion texture with TEXCOORD2 and the wave texture with TEXCOORD1; that crossing is kept.
// Per pixel: the energy texel at the base UV offset by 0.25 x the distortion texel's rg, times
// the wave texel, times the diffuse. State (t0_p0): ONE/ONE additive, no depth write, depth test
// LESSEQUAL, no cull, no fog. Stored values throughout, like the MeshAdditive sky adapter:
// texels without sRGB decode, ALBEDO the stored value (docs/rendering.md, colour policy). The
// clock is eawr_shield_time, which no engine clock writes (Godot's TIME is not read).
inline constexpr std::string_view meshshield_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never, blend_add;
uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D WaveTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D DistortionTexture : filter_linear_mipmap, repeat_enable;
uniform vec4 Color;
uniform float EdgeBrightness;
uniform float BaseUVScale;
uniform float WaveUVScale;
uniform float DistortUVScale;
uniform float BaseUVScrollRate;
uniform float WaveUVScrollRate;
uniform float DistortUVScrollRate;
uniform float eawr_shield_time;
varying vec2 eawr_tex0;
varying vec2 eawr_tex1;
varying vec2 eawr_tex2;
varying vec4 eawr_diffuse;

void vertex() {
    eawr_tex0 = BaseUVScale * UV + vec2(0.0, eawr_shield_time * BaseUVScrollRate);
    eawr_tex1 = DistortUVScale * UV + vec2(0.0, eawr_shield_time * DistortUVScrollRate);
    eawr_tex2 = WaveUVScale * UV + vec2(0.0, eawr_shield_time * WaveUVScrollRate);
    // A vs_1_1 colour output saturates.
    eawr_diffuse = clamp(COLOR * clamp(CUSTOM0.y + EdgeBrightness, 0.0, 1.0) * Color, 0.0, 1.0);
}

// ALBEDO under the stored-value output (docs/rendering.md, colour policy);
// the Compatibility fallback compiles compatibility_albedo_writer instead.
vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void fragment() {
    vec4 distortion_texel = texture(DistortionTexture, eawr_tex2);
    vec4 texel = texture(BaseTexture, eawr_tex0 + distortion_texel.xy * 0.25);
    vec4 wave_texel = texture(WaveTexture, eawr_tex1);
    ALBEDO = eawr_stored_albedo((texel * wave_texel * eawr_diffuse).rgb);
}
)GODOT";

// The material's effect clock binding (seconds).
inline constexpr std::string_view meshshield_time_binding = "eawr_shield_time";

[[nodiscard]] inline bool shield_name_equal(const std::string_view left, const std::string_view right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
}

// The two shield effects, in either spelling (CEM-05), share the existing ability visibility gate.
[[nodiscard]] inline bool shield_program(const std::string_view program) {
    return assets::same_effect(program, legacy::mesh_shield::family.program)
        || assets::same_effect(program, legacy::mesh_shield::farseer_family.program);
}

// The first sub-object named SHIELD, case ignored (BP-17, the debug build), or nullopt.
[[nodiscard]] inline std::optional<std::uint32_t> shield_mesh_index(const assets::Model& model, std::string_view name = "shield") {
    for (std::uint32_t index = 0; index < model.meshes.size(); ++index) {
        if (shield_name_equal(model.meshes[index].name, name)) return index;
    }
    return std::nullopt;
}

// WST-12: the cloak's sub-objects, by the names the debug build's stealth handler switches: every sub-object with BASEMESH
// in its name hides and every one with STEALTH in it shows while a unit is cloaked, case ignored (`BaseMesh_LOD0`).
inline constexpr std::string_view cloak_base_mesh_name = "basemesh";
inline constexpr std::string_view stealth_mesh_name = "stealth";
[[nodiscard]] inline bool cloak_switches(const std::string_view mesh, const std::string_view word) {
    return std::search(mesh.begin(), mesh.end(), word.begin(), word.end(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    }) != mesh.end();
}
// The STEALTH sub-objects to draw at the level of detail `lod` of the whole model (scene::placement_mesh_lod), picked like all its
// other meshes: those without a level and those of that level. A cloak that lacks the level is not drawn.
[[nodiscard]] inline std::vector<std::uint32_t> stealth_mesh_indices(const assets::Model& model, const int lod) {
    std::vector<std::uint32_t> result;
    for (std::uint32_t index = 0; index < model.meshes.size(); ++index) {
        const std::string& name = model.meshes[index].name;
        if (cloak_switches(name, stealth_mesh_name) && scene::mesh_lod_selected(scene::mesh_levels(name), lod)) result.push_back(index);
    }
    return result;
}
// A STEALTH surface that compose_shell_pieces draws. One with another effect (the heroes on land) is drawn as every other surface
// of its unit, but only while the cloak is on.
[[nodiscard]] inline bool cloak_shell_surface(const std::string_view mesh, const std::string_view shader) {
    return cloak_switches(mesh, stealth_mesh_name) && shield_program(shader);
}

// A MeshShield submesh's material: its authored parameters (the three textures by name, bound
// by the caller) and the clock at 0. An effect that is not there is drawn by the green placeholder (ALDEFAULT-01) with
// nothing of the shield's own: it fades with its object like any other placeholder.
[[nodiscard]] inline MaterialDescription meshshield_material(const assets::Submesh& submesh, const bool cloak = false,
    const bool effect_missing = false) {
    if (effect_missing) {
        const auto& family = legacy::missing_effect::family;
        return {
            .schema_version = MaterialDescription::current_schema_version,
            .route = MaterialRoute::legacy_effect,
            .pass = RenderPass::opaque,
            .program = std::string(family.program),
            .technique = std::string(family.technique),
            .pass_name = std::string(family.pass_name),
            .bindings = {},
        };
    }
    if (assets::same_effect(submesh.shader, legacy::mesh_shield::farseer_family.program)) {
        const auto& family = legacy::mesh_shield::farseer_family;
        MaterialDescription rim{
            .schema_version = MaterialDescription::current_schema_version,
            .route = MaterialRoute::legacy_effect,
            .pass = RenderPass::transparent,
            .program = std::string(family.program),
            .technique = std::string(family.technique),
            .pass_name = std::string(family.pass_name),
            .bindings = {},
        };
        for (const assets::MaterialParameter& parameter : submesh.parameters) {
            rim.bindings.push_back({parameter.name, parameter.value});
        }
        if (cloak) rim.bindings.push_back({"eawr_cloak_tint_enabled", 1.0F});
        return rim;
    }
    MaterialDescription material{
        .schema_version = MaterialDescription::current_schema_version,
        .route = MaterialRoute::modern_spatial,
        .pass = RenderPass::transparent,
        .program = std::string(meshshield_shader),
        .technique = {},
        .pass_name = {},
        .bindings = {},
    };
    material.keeps_strength = true; // FW-31
    material.authored_normals = true; // BP-23: the bright side
    if (cloak) {
        // WST-12: only the cloak shader accepts the model RGBA multiplier. The DEFEND surface
        // keeps its established adapter; shared meshes receive independent instance values.
        const auto uniforms = material.program.find("varying vec2 eawr_tex0;");
        material.program.insert(uniforms,
            "instance uniform vec3 eawr_unit_light_scale = vec3(1.0);\n");
        const std::string original = "(texel * wave_texel * eawr_diffuse).rgb";
        material.program.replace(material.program.find(original), original.size(),
            "(texel * wave_texel * eawr_diffuse).rgb * eawr_unit_light_scale");
    }
    for (const assets::MaterialParameter& parameter : submesh.parameters) {
        material.bindings.push_back({parameter.name, parameter.value});
    }
    material.bindings.push_back({std::string(meshshield_time_binding), 0.0F});
    return material;
}

// LBS-12: the dome of a land base shield takes its object's colour in place of the material's own `Color`.
inline void tint_shield(MaterialDescription& material, const std::array<float, 4>& colour) {
    const assets::Vec4f value{colour[0], colour[1], colour[2], colour[3]};
    for (MaterialBinding& binding : material.bindings) {
        if (!shield_name_equal(binding.name, "Color")) continue;
        binding.value = value;
        return;
    }
    material.bindings.push_back({"Color", value});
}

} // namespace eawr::presentation::godot_backend
