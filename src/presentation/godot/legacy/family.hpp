#pragma once

#include "bindings.hpp"
#include "eawr/presentation/renderer.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Engine-free description of one legacy effect family whose Godot adapter
// lives in its own file under legacy/ (WP-43). The renderer consults the
// registry only for selectors (program and technique) outside its original
// selector table, so a family file never changes an existing adapter's source,
// bindings or pass. A family may add a technique to an original program
// (#199: the bump colorize DX9 technique beside its fixed-function row).
namespace eawr::presentation::godot_backend::legacy {

// A shader uniform a family binds after the consumer bindings and the shared
// legacy constants. Authored parameters reach the adapter through these typed
// eawr_* uniforms, whatever ALO chunk kind carried them.
using UniformValue = std::variant<float, std::array<float, 2>, std::array<float, 3>, std::array<float, 4>>;

struct Uniform final {
    std::string_view name;
    UniformValue value;
};

// Each sampled binding declares a neutral fallback for unresolved viewer assets.
enum class TexturePlaceholder { black, flat_normal };

// What a sampler reads when its texture parameter is left unset by the material (legacy #9684). The original gives every
// effect parameter an instance entry and, for a texture the material does not author, binds a null texture on the effect
// at every draw (debug build). A stage that samples a null texture then reads a fixed texel that depends on the stage's
// pixel-shader model, measured on the system Direct3D 9 runtime with an invented effect on two hardware adapters
// (tests/presentation/renderer/unbound_texture_oracle.py): a ps_1_x stage reads (1, 1, 1, 1), a ps_2_0 stage (0, 0, 0, 1).
// `refused` is a family whose stage model, or whose rule, is not established: it keeps refusing an unset texture.
enum class UnboundSampler { refused, white, black_opaque };

[[nodiscard]] constexpr std::array<std::uint8_t, 4> unbound_texel(const UnboundSampler rule) noexcept {
    return rule == UnboundSampler::white ? std::array<std::uint8_t, 4>{255, 255, 255, 255}
                                         : std::array<std::uint8_t, 4>{0, 0, 0, 255};
}

struct TextureBinding final {
    std::string_view name;
    TexturePlaceholder placeholder{TexturePlaceholder::black};
    UnboundSampler unbound{UnboundSampler::refused};
};

// Why a family's texture binding cannot be consumed, or nullopt. An unset texture is accepted only where the family
// declares retail's rule for it; one that is authored more than once or as a value that is not a texture never is.
[[nodiscard]] inline std::optional<std::string> sampler_problem(
    const MaterialDescription& material, const TextureBinding& binding) {
    const std::size_t bound = bindings::count(material, binding.name);
    if (bound == 0) {
        if (binding.unbound != UnboundSampler::refused) return std::nullopt;
        return "binds no " + std::string(binding.name) + "; an unbound sampler's result is not established";
    }
    if (bound > 1) return "binds " + std::string(binding.name) + " more than once";
    if (!std::holds_alternative<std::string>(bindings::find(material, binding.name)->value)) {
        return "binds " + std::string(binding.name) + " as a value that is not a texture";
    }
    return std::nullopt;
}

struct Family final {
    std::string_view program;
    std::string_view technique;
    std::string_view pass_name;
    bool opaque{};
    bool transparent{};
    // Whether ordinary scene shadows modulate this material. Lit adapters
    // and the fixed-colour missing-effect placeholder receive them. A pass
    // that excludes shadows has no shadow-receiving form, so the renderer keeps its unshaded source
    // even when a lighting state requests shadows; that is not a variant
    // failure.
    bool receives_shadows{};
    // The vertex stage reads the scene wind and clock (#147), which the
    // renderer binds as eawr_wind and eawr_scene_time.
    bool reads_wind{};
    // The pixel stage samples the scene's sky cube (a reflection of the background), which the renderer binds as
    // eawr_sky_cube on every material of the family; a scene without one binds a black cube.
    bool reads_sky_cube{};
    // Texture bindings besides BaseTexture that the adapter samples. Each
    // must reach the upload as its own per-binding texture; the renderer
    // never substitutes the base texture for one (gate MULTITEX-01).
    std::span<const TextureBinding> binding_textures{};
    // The vertex stage reads the authored binormal from CUSTOM0 as
    // coefficients of the unit tangent, the unit normal and their cross
    // product, so it survives skinning; Godot's own BINORMAL is always
    // cross(NORMAL, TANGENT), which authored frames often are not (#199).
    bool authored_binormals{};
    // The vertex stage reads the normal as authored in the mesh's own space (the shield edge term reads its
    // third component there), not the bind-model-space normal a rigid bone-attached mesh is uploaded with.
    // The upload carries it in CUSTOM0 (legacy::authored_normal_channel), like the binormal above, so that
    // skinning does not rotate it. A family sets this or authored_binormals, never both.
    bool bone_space_normals{};
    // The adapter source for a render pass the family admits.
    std::string_view (*shader)(RenderPass pass) noexcept {};
    // Why the authored bindings cannot reach this adapter, or nullopt. The
    // text completes "legacy material family '<program>' ...".
    std::optional<std::string> (*binding_problem)(const MaterialDescription& material) {};
    // Typed uniforms derived from bindings that passed binding_problem.
    std::vector<Uniform> (*uniforms)(const MaterialDescription& material) {};
};

// The CUSTOM0 value of an authored_binormals family: (a, b, c) with
// binormal = a t + b n + c cross(n, t) for the unit tangent t and unit normal
// n the upload stores (Cramer's rule on that basis). A vertex whose tangent is
// parallel to its normal has no such basis and keeps the binormal's
// projection on t and n.
[[nodiscard]] inline std::array<float, 3> binormal_coefficients(const std::array<float, 3>& normal,
    const std::array<float, 3>& tangent, const std::array<float, 3>& binormal) noexcept {
    const auto cross = [](const std::array<float, 3>& u, const std::array<float, 3>& v) {
        return std::array<float, 3>{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
    };
    const auto dot = [](const std::array<float, 3>& u, const std::array<float, 3>& v) {
        return u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
    };
    const std::array<float, 3> side = cross(normal, tangent);
    const std::array<float, 3> normal_side = cross(normal, side);
    const float determinant = dot(tangent, normal_side);
    if (!(determinant < -1.0e-6F || determinant > 1.0e-6F)) {
        return {dot(binormal, tangent), dot(binormal, normal), 0.0F};
    }
    return {dot(binormal, normal_side) / determinant, dot(tangent, cross(binormal, side)) / determinant,
        dot(tangent, cross(normal, binormal)) / determinant};
}

// The CUSTOM0 value of a bone_space_normals family: the authored (mesh-space) unit normal, in render axes.
// A zero normal stays zero.
[[nodiscard]] inline std::array<float, 3> authored_normal_channel(const std::array<float, 3>& normal) noexcept {
    const float length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (!(length > 0.0F)) return {0.0F, 0.0F, 0.0F};
    return {normal[0] / length, normal[1] / length, normal[2] / length};
}

// Whether a family's meshes carry a CUSTOM0 channel (and what it holds is decided by the two flags above).
[[nodiscard]] constexpr bool carries_custom0(const bool authored_binormals, const bool bone_space_normals) noexcept {
    return authored_binormals || bone_space_normals;
}

// The normal a rigid mesh vertex is uploaded with: the authored (mesh-space) one for a family that reads it there,
// else the bind-model-space one every other family lights with.
template <typename Normal>
[[nodiscard]] constexpr const Normal& upload_normal(
    const bool bone_space_normals, const Normal& authored, const Normal& bind_space) noexcept {
    return bone_space_normals ? authored : bind_space;
}

} // namespace eawr::presentation::godot_backend::legacy
