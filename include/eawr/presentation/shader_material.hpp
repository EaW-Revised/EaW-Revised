#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/shader_evaluation.hpp"
#include "eawr/presentation/shader_lowering.hpp"
#include "eawr/presentation/shader_stage.hpp"
#include "eawr/presentation/shader_techniques.hpp"

namespace eawr::presentation::shader_material {
inline constexpr std::uint32_t policy_version = 37U;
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
namespace changes {
// These bits describe what can change a register. Preshader targets inherit the
// union of their inputs, including partial writes to an otherwise direct register.
enum Change : unsigned { first_upload = 1U, view = 2U, environment = 4U, clock_value = 8U, motion = 16U, object = 32U, clouds = 64U };
[[nodiscard]] constexpr unsigned dependency(shader_bindings::EngineInput input) noexcept {
    using Engine = shader_bindings::EngineInput;
    switch (input) {
    case Engine::world: case Engine::world_inverse: case Engine::skin_palette: return motion;
    case Engine::world_view: case Engine::world_view_inverse: case Engine::world_view_projection:
    case Engine::eye_object_position: return motion | view;
    case Engine::sun_object_direction: return motion | environment;
    case Engine::view: case Engine::view_inverse: case Engine::projection:
    case Engine::view_projection: case Engine::eye_position: return view;
    case Engine::time: return clock_value;
    // SAC-29: object_values supplies the same full-strength pair to every draw.
    // A real per-entity fade still excludes that piece in batch_reject.
    case Engine::distance_fade: return first_upload;
    case Engine::light_scale: case Engine::wind_bend: return object;
    case Engine::cloud_u: case Engine::cloud_v: return clouds;
    case Engine::resolution: case Engine::ambient: case Engine::sun_direction: case Engine::sun_view_direction:
    case Engine::sun_diffuse: case Engine::sun_specular: case Engine::sh_all: case Engine::sh_fill: case Engine::fog:
    case Engine::fog_u: case Engine::fog_v:
    case Engine::wind_grass: return environment;
    case Engine::sky_texture: case Engine::fog_texture: case Engine::cloud_texture: return 0U;
    }
    return 0U;
}
} // namespace changes
// What the renderer gives an effect for the object it draws, besides its place: the light scale with the opacity as alpha (SAC-33),
// the distance fade at full strength (SAC-29) and the bend of a plant (SAC-40). An effect may declare any of them without using
// it, and an evaluation fails without it. So a single object, a group and a new surface all take the whole list from here.
struct ObjectValue final { shader_bindings::EngineInput input{}; std::array<float, 4U> value{}; };
[[nodiscard]] constexpr std::array<ObjectValue, 3U> object_values(const std::array<float, 3U>& light, const float opacity = 1.0F,
    const std::array<float, 4U>& bend = {}) noexcept {
    using Engine = shader_bindings::EngineInput;
    return {{{Engine::light_scale, {light[0], light[1], light[2], opacity}}, {Engine::distance_fade, {0.0F, 1.0F, 0.0F, 0.0F}},
        {Engine::wind_bend, bend}}};
}
struct Uniform final {
    std::string name;
    shader_lowering::Type type;
    std::size_t word{};
    std::size_t binding{};
    bool instance{};
    unsigned reads{};
    bool computed{};
    bool derived{};
};
struct Stage final {
    shader_evaluation::Plan updates;
    std::vector<Uniform> uniforms;
};
// UMT-03: what a stage reads from a texture parameter the material leaves unset, by its pixel-shader model. Shader model 3
// was not measured and keeps refusing the surface.
enum class UnsetTexel : std::uint8_t { refused, white, black_opaque };
[[nodiscard]] constexpr UnsetTexel unset_texel(const std::uint32_t pixel_major) noexcept {
    return pixel_major == 1U ? UnsetTexel::white : pixel_major == 2U ? UnsetTexel::black_opaque : UnsetTexel::refused;
}
struct Texture final {
    std::string uniform, parameter, default_name;
    std::optional<shader_bindings::EngineInput> engine;
    UnsetTexel unset{UnsetTexel::refused}; // of the stage of this variant that samples it
};
struct ParameterRecipe final {
    std::size_t parameter{};
    std::string name;
    shader_bindings::NumericShape shape;
};
// `wind`: cards that turn, or an effect that reads the wind of the grass. Each object keeps its own room for that (G-10).
enum class BatchSupport { transform, pass, preshader, palette, one_row_column_matrix, unsupported, slots, wind };
// Owned CPU program. Retains neither borrowed effect bytes nor compiler handles.
struct Program final {
    BatchSupport batch{BatchSupport::unsupported};
    bool derive_transform{};
    bool engine_position{}; // SAC-39: the vertex program puts the vertex exactly where the engine would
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
    // A render state, which is chosen once at the upload, depends on something that can change later: the owner's colour or an
    // engine value other than the light scale's alpha. provider_refusal turns it into a refusal.
    bool changing_state{};
    // The vertex program came from a skinned effect and now reads one bone transform, the object's own (SAC-27). Such a
    // program can draw a surface whose vertices the renderer has already posed; another one cannot.
    bool posed_bones{};
    // SAC-35 replaces a weighted sum of identical rows. Check its weights on the actual mesh before binding.
    bool weighted_bones{};
    // The effect declares the bone transforms, so an update must supply them, also when the program reads none of them.
    bool bone_inputs{};
    // SAC-28, SAC-29. A sampled pass consumes the grid at its own coordinates.
    enum class FogOfWar { unavailable, stage, sampled };
    FogOfWar fog_of_war{};
    bool shadow_receiver{}, blend_on_shadow_receiver{}; // SAC-30. Only lit passes can receive a shadow.
    // The vertex stage writes a FOG output and the pass blends toward the environment's fog colour (S-37).
    bool fogged{};
    std::vector<Texture> textures;
    std::vector<MaterialBinding> instance_defaults;
    // AlphaBlendEnable set by an effect parameter: material is the blend-off material, blend_on_* the blend-on one (same
    // bindings), and the evaluated state at this index of the stage state plans picks between them per instance.
    std::optional<std::size_t> blend_state;
    bool blend_follows_alpha{}; // that switch reads the light scale's alpha, the one value that may change it later (SAC-32)
    bool writes_depth{true};
    bool alpha_depth_prepass{}; // S-30. Also used when generating the render mode.
    bool alpha_limit{}; // the pass has an alpha test, so what it blends has soft edges (S-42)
    [[nodiscard]] bool shadow_pass(RenderPass pass) const noexcept {
        return pass == RenderPass::opaque || pass == RenderPass::alpha_tested
            || (pass == RenderPass::transparent && alpha_depth_prepass);
    }
    bool bends{}; // the vertex stage reads the wind (SAC-40), directly or in its preshader
    bool reads_bend{}; // any stage, preshader or state reads the bend value of the object, so each object calculates its own
    bool clump_centres{}; // the effect asks for the grass kind of vertex: its second texture coordinate is the middle of a clump (G-03)
    float clump_bend{1.0F}; // the BendScale the effect declares
    bool opaque_phase{}; // the effect belongs to the phase of the solid objects, also when its pass blends (S-42)
    bool before_unit_shadows{}; // its phase comes before the shadows of the units, so these darken it (FOW-04)
    std::string filter_note; // S-31: a mix of texture filters that is drawn as the nearest one there is
    RenderPass blend_on_pass{RenderPass::transparent};
    std::shared_ptr<const std::string> blend_on_program;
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
// A uniform of every translated program, so that one prepared program serves all places: 0 in the world; from 1 on a surface of
// the background scene, which takes no distance fog; 2 a sky, which lies at the far end and never covers anything.
inline constexpr std::string_view background_uniform = "eawr_background";
// The same factor as MaterialDescription::depth_scale (BP-75) as a value of the program. Ours is written into the text (depth_band_source.hpp).
// It stays 1 where the depth buffer cannot hold the small numbers.
inline constexpr std::string_view depth_scale_uniform = "eawr_depth_scale";

// Takes a vertex from the rest pose of its model, in which the shared upload stores it, back to its own mesh, in the source basis.
// A uniform of every translated program, because an effect may use that space directly (SAC-36).
inline constexpr std::string_view mesh_frame_uniform = "eawr_mesh_frame";
// The other way: the place of that mesh in the rest pose, for the programs that build their matrices from the model matrix.
inline constexpr std::string_view mesh_place_uniform = "eawr_mesh_place";
// True for an object that the original merges at map load (BML-01).
inline constexpr std::string_view merged_uniform = "eawr_merged";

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
    const shader_techniques::PassBoundary& pass, Limits limits = {}, bool packed_uv = false);

struct Instance final {
    MaterialDescription material;
    shader_evaluation::Output vertex, fragment;
    std::vector<MaterialBinding> parameters;
    bool valid{};
    bool blend_on{}; // the blend-on material of a Program with a blend_state is selected
};
// Allocate outside draw; update retains all buffers and binding names.
[[nodiscard]] Instance make_instance(const Program& program);
// The material an evaluated instance draws with. `blend_on` alone names the pass from one update to the next, so that objects with
// different alphas do not copy the source text in every frame; the instance keeps the blend-off source.
[[nodiscard]] MaterialDescription drawn_material(const Program& program, const Instance& instance);
// The text of a surface whose depth is not that of its place: a sky at the far end, a planet in its band (BP-75). It writes a
// position of its own also where the vertex is left to the engine (SAC-39). Such a text is an object of its own, so that nothing that knows a program by its shared text takes
// the one for the other. For a program that writes its position in any case it is the same object.
[[nodiscard]] std::shared_ptr<const std::string> background_program(const std::shared_ptr<const std::string>& program);
[[nodiscard]] core::Result<void> update(const Program& program,
    shader_evaluation::Inputs inputs, Instance& instance);
// Where a solid object whose pass blends stands among all that the engine blends (S-42).
[[nodiscard]] std::int32_t solid_phase_priority(const Program& program) noexcept;
// The pass of an evaluated instance is blended and writes depth. It stays what it is: see Program::changing_state.
[[nodiscard]] bool blends_with_depth(const Program& program, const Instance& instance) noexcept;
} // namespace eawr::presentation::shader_material
