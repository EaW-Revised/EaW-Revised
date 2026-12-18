#pragma once

#include "bump_colorize.hpp"
#include "dx8_mesh.hpp"
#include "family.hpp"
#include "grass.hpp"
#include "galactic_closeup.hpp"
#include "mesh_additive.hpp"
#include "mesh_additive_2x.hpp"
#include "mesh_additive_anisotropic.hpp"
#include "mesh_bump_spec_glow_colorize.hpp"
#include "mesh_additive_offset.hpp"
#include "mesh_additive_vcolor.hpp"
#include "mesh_alpha_scroll.hpp"
#include "mesh_bump_light.hpp"
#include "mesh_bump_reflect_colorize.hpp"
#include "mesh_glow.hpp"
#include "mesh_heat.hpp"
#include "mesh_gloss_colorize.hpp"
#include "mesh_solid_color.hpp"
#include "rskin.hpp" // include-guard: keep
#include "planet_deathstar.hpp"
#include "mesh_shield.hpp"
#include "missing_effect.hpp"
#include "tree.hpp"

#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The legacy/ family table (WP-43). Adding a family is one include and one
// row here; renderer_contract.cpp and renderer.cpp reach every row through
// the functions below and never name a family. A family is found only by an
// exact, case-sensitive program and technique, like the renderer's original
// selector table; a program may have an original row and families for other
// techniques (#199).
namespace eawr::presentation::godot_backend::legacy {

inline constexpr Family families[]{
    mesh_additive::family,
    mesh_additive_offset::family,
    mesh_additive_vcolor::family,
    mesh_solid_color::family,
    mesh_gloss_colorize::family,
    tree::family,
    grass::family,
    bump_colorize::mesh_family,
    bump_colorize::rskin_family,
    dx8_mesh::batch_mesh_gloss_family,
    dx8_mesh::batch_mesh_alpha_family,
    dx8_mesh::mesh_alpha_gloss_family,
    missing_effect::family,
    mesh_additive_2x::family,
    mesh_bump_spec_glow_colorize::family,
    rskin::additive_family,
    rskin::alpha_family,
    mesh_shield::family,
    mesh_shield::farseer_family,
    planet_deathstar::family,
    galactic_closeup::body_family,
    galactic_closeup::lights_family,
    mesh_alpha_scroll::family,
    rskin::alpha_gloss_family,
    mesh_glow::family,
    mesh_bump_light::family,
    mesh_bump_reflect_colorize::mesh_family,
    mesh_bump_reflect_colorize::rskin_family,
    mesh_bump_reflect_colorize::untinted_mesh_family,
    mesh_heat::family,
    mesh_additive_anisotropic::family,
};

[[nodiscard]] inline std::span<const Family> registry() noexcept {
    return {std::begin(families), std::end(families)};
}

[[nodiscard]] inline const Family* find_family(
    const std::string_view program, const std::string_view technique) noexcept {
    for (const Family& family : families) {
        if (family.program == program && family.technique == technique) return &family;
    }
    return nullptr;
}

[[nodiscard]] inline const Family* find_family(const MaterialDescription& material) noexcept {
    return material.route == MaterialRoute::legacy_effect
        ? find_family(material.program, material.technique) : nullptr;
}

// Whether the family admits the material's render pass.
[[nodiscard]] inline bool admits_pass(const Family& family, const RenderPass pass) noexcept {
    return (pass == RenderPass::opaque && family.opaque)
        || (pass == RenderPass::transparent && family.transparent);
}

// The adapter source for an exact selector of a legacy/ family, independently
// of validate_material, or nullopt.
[[nodiscard]] inline std::optional<std::string_view> shader_source(const MaterialDescription& material) {
    const Family* family = find_family(material);
    if (family == nullptr || material.pass_name != family->pass_name
        || !admits_pass(*family, material.pass) || family->binding_problem(material)) {
        return std::nullopt;
    }
    const std::string_view source = family->shader(material.pass);
    return source.empty() ? std::nullopt : std::optional<std::string_view>{source};
}

// False only for a legacy/ family whose pass reads no engine light; every
// other legacy selector keeps the renderer's shadow-receiving variant rule.
[[nodiscard]] inline bool receives_shadows(const MaterialDescription& material) noexcept {
    const Family* family = find_family(material);
    return family == nullptr || family->receives_shadows;
}

// True only for a legacy/ family whose vertex stage reads the scene wind.
[[nodiscard]] inline bool reads_wind(const MaterialDescription& material) noexcept {
    const Family* family = find_family(material);
    return family != nullptr && family->reads_wind;
}

// True only for a legacy/ family whose pixel stage samples the scene's sky cube.
[[nodiscard]] inline bool reads_sky_cube(const MaterialDescription& material) noexcept {
    const Family* family = find_family(material);
    return family != nullptr && family->reads_sky_cube;
}

// A-12/AVC-05: these programmable additive passes read the scene's TIME.
// Offset-only additive materials and lit hulls have no effect-clock input.
// A zero XY rate needs no per-tick write, including unused nonzero Z/W.
[[nodiscard]] inline bool reads_effect_time(const MaterialDescription& material) noexcept {
    const Family* family = find_family(material);
    if (family != nullptr && (family->program == planet_deathstar::family.program
            || family->program == galactic_closeup::body_family.program
            || family->program == galactic_closeup::lights_family.program)
        && material.pass_name == family->pass_name && admits_pass(*family, material.pass)) {
        return bindings::scalar_or(material, "CloudScrollRate", 0.0025F) != 0.0F;
    }
    if (family == nullptr || material.pass_name != family->pass_name || !admits_pass(*family, material.pass)) {
        return false;
    }
    if (family->program == mesh_shield::family.program) return mesh_shield::reads_effect_time(material);
    if (family->program == mesh_alpha_scroll::family.program || family->program == mesh_heat::family.program) {
        const auto scroll = bindings::vector_or(material, "UVScrollRate", {0.0F, 0.0F, 0.0F, 0.0F});
        return scroll[0] != 0.0F || scroll[1] != 0.0F;
    }
    if (family->program != mesh_additive::family.program && family->program != mesh_additive_vcolor::family.program
        && family->program != mesh_additive_2x::family.program && family->program != rskin::additive_family.program) {
        return false;
    }
    const auto rate = bindings::vector_or(material, "UVScrollRate", {0.0F, 0.0F, 0.0F, 0.0F});
    return rate[0] != 0.0F || rate[1] != 0.0F;
}
[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    const Family* family = find_family(material);
    return family == nullptr ? std::vector<Uniform>{} : family->uniforms(material);
}

// The texture bindings besides BaseTexture that the material's legacy/ family
// samples; each must reach the upload as a per-binding texture.
[[nodiscard]] inline std::span<const TextureBinding> binding_textures(const MaterialDescription& material) noexcept {
    const Family* family = find_family(material);
    return family == nullptr ? std::span<const TextureBinding>{} : family->binding_textures;
}

// The retail rule for a sampler of the material's family whose texture parameter the material leaves unset, or `refused`
// for a name the family does not sample or has no rule for (legacy #9684).
[[nodiscard]] inline UnboundSampler unbound_sampler(const MaterialDescription& material, const std::string_view name) noexcept {
    for (const TextureBinding& binding : binding_textures(material)) {
        if (binding.name == name) return binding.unbound;
    }
    return UnboundSampler::refused;
}

// Whether the material's legacy/ family reads authored binormals (CUSTOM0).
[[nodiscard]] inline bool authored_binormals(const MaterialDescription& material) noexcept {
    if (material.authored_binormals) return true;
    const Family* family = find_family(material);
    return family != nullptr && family->authored_binormals;
}

// Whether the material's legacy/ family reads the normal in the mesh's authored space.
[[nodiscard]] inline bool bone_space_normals(const MaterialDescription& material) noexcept {
    const Family* family = find_family(material);
    return family != nullptr && family->bone_space_normals;
}

// Whether the material's meshes upload a CUSTOM0 channel (authored binormal or authored normal).
[[nodiscard]] inline bool carries_custom0(const MaterialDescription& material) noexcept {
    return carries_custom0(authored_binormals(material), bone_space_normals(material));
}

} // namespace eawr::presentation::godot_backend::legacy
