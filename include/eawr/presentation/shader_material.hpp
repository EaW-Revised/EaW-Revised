#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/shader_evaluation.hpp"
#include "eawr/presentation/shader_lowering.hpp"
#include "eawr/presentation/shader_stage.hpp"
#include "eawr/presentation/shader_techniques.hpp"

namespace eawr::presentation::shader_material {
inline constexpr std::uint32_t policy_version = 12U;
namespace diagnostic_codes {
inline constexpr std::string_view interface_mismatch = "EAWR-SHADER-MATERIAL-0001";
inline constexpr std::string_view semantic = "EAWR-SHADER-MATERIAL-0002";
inline constexpr std::string_view resource = "EAWR-SHADER-MATERIAL-0003";
inline constexpr std::string_view state = "EAWR-SHADER-MATERIAL-0004";
inline constexpr std::string_view limit = "EAWR-SHADER-MATERIAL-0005";
}
struct ClipDepthTransform final { std::int32_t z_scale{}, w_scale{}; };
// The selected bridge preserves D3D [0,w] depth. Both target backends
// reverse it: Compatibility [-w,w], RenderingDevice [0,w].
[[nodiscard]] inline constexpr ClipDepthTransform clip_depth_transform(bool compatibility) noexcept {
    return {compatibility ? -2 : -1, 1};
}
struct Uniform final {
    std::string name;
    shader_lowering::Type type;
    std::size_t word{};
    std::size_t binding{};
    bool instance{};
};
struct Stage final {
    shader_evaluation::Plan updates;
    std::vector<Uniform> uniforms;
};
struct Texture final {
    std::string uniform, parameter, default_name;
    std::optional<shader_bindings::EngineInput> engine;
};
struct ParameterRecipe final {
    std::size_t parameter{};
    std::string name;
    shader_bindings::NumericShape shape;
};
// Owned CPU program. Retains neither borrowed effect bytes nor compiler handles.
struct Program final {
    MaterialDescription material;
    // Every vertex semantic the stages actually read, one bit per (usage, index): bit usage for index 0 and bit
    // 16 + usage for index 1. Position and the first UV set are carried by every mesh; normal, tangent and binormal
    // by the shared upload (the binormal in CUSTOM0, material.authored_binormals). Colour and the second UV set are
    // not qualified yet: shader_material_route's provider_refusal turns them into a refusal.
    std::uint32_t vertex_semantics{};
    Stage vertex, fragment;
    std::vector<ParameterRecipe> parameters;
    // The effect parameter index of the engine-fed team colour (the parameter named `colorization_parameter` that an
    // update plan reads), when there is one. Every uniform that depends on it is a per-instance uniform: the colour
    // is a per-entity input (shader-evaluation.md: team colour is a material parameter override), supplied to
    // Surface::update; an entity without one keeps the authored value or the effect's own declared default.
    std::optional<std::size_t> colorization;
    // The vertex stage writes a FOG output and the pass blends toward the environment's fog colour (S-37).
    bool fogged{};
    std::vector<Texture> textures;
    std::vector<MaterialBinding> instance_defaults;
    // AlphaBlendEnable set by an effect parameter: material is the blend-off material, blend_on_* the blend-on one (same
    // bindings), and the evaluated state at this index of the stage state plans picks between them per instance.
    std::optional<std::size_t> blend_state;
    RenderPass blend_on_pass{RenderPass::transparent};
    std::string blend_on_program;
    std::size_t retained_bytes{};
};
// The D3D vertex-element usages the semantic mask names (D3DDECLUSAGE values).
inline constexpr std::uint32_t usage_position = 0U, usage_normal = 3U, usage_texcoord = 5U, usage_tangent = 6U,
    usage_binormal = 7U, usage_color = 10U;
[[nodiscard]] constexpr std::uint32_t vertex_semantic_bit(const std::uint32_t usage, const std::uint32_t index) noexcept {
    return 1U << (usage + (index ? 16U : 0U));
}
// What the renderer carries for a native material today: position, UV set 0, normal, tangent, binormal and colour 0 (the
// shared upload's packed colour channel; S-34).
inline constexpr std::uint32_t carried_vertex_semantics = vertex_semantic_bit(usage_position, 0U)
    | vertex_semantic_bit(usage_texcoord, 0U) | vertex_semantic_bit(usage_normal, 0U)
    | vertex_semantic_bit(usage_tangent, 0U) | vertex_semantic_bit(usage_binormal, 0U)
    | vertex_semantic_bit(usage_color, 0U);
// "NORMAL0 TANGENT0 ..." for reports and refusal text.
[[nodiscard]] std::string vertex_semantic_names(std::uint32_t mask);

// The effect parameter the engine overrides per entity with the owner's colour (name match, no effect-name list).
inline constexpr std::string_view colorization_parameter = "Colorization";

struct Limits final {
    std::size_t source_bytes{1024U * 1024U}, ports{256U}, uniforms{4096U};
};
// S-13..21: reconcile actual backend reflection with the lowerer's ports and
// the typed binding/update plans. Unknown vertex associations, resources,
// states and sampler realizations refuse; emitted identifier spelling is
// never used as a D3D semantic or register identity.
[[nodiscard]] core::Result<Program> assemble(const assets::EffectView& effect,
    const shader_runtime::StageArtifact& vertex, const shader_runtime::StageArtifact& fragment,
    const shader_techniques::PassBoundary& pass, Limits limits = {});

struct Instance final {
    MaterialDescription material;
    shader_evaluation::Output vertex, fragment;
    std::vector<MaterialBinding> parameters;
    bool valid{};
    bool blend_on{}; // the blend-on material of a Program with a blend_state is selected
};
// Allocate outside draw; update retains all buffers and binding names.
[[nodiscard]] Instance make_instance(const Program& program);
[[nodiscard]] core::Result<void> update(const Program& program,
    shader_evaluation::Inputs inputs, Instance& instance);
} // namespace eawr::presentation::shader_material
