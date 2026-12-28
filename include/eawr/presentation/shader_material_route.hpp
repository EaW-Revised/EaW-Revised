#pragma once
#include "eawr/presentation/shader_material.hpp"

namespace eawr::presentation::shader_activation { struct Generation; }
#include <array>
#include <memory>
#include <optional>
#include <iosfwd>

namespace eawr::presentation::shader_material::routing {
// Unknown driver names cannot stand in for actual PCI vendor identity.
[[nodiscard]] std::optional<std::uint32_t> recognized_pci_vendor(std::string_view name) noexcept;
using Matrix = std::array<float, 16U>;
// W-06. Convert the renderer's wind to the original direction and speed.
[[nodiscard]] std::array<float, 4U> grass_wind(std::array<float, 3U> render_wind) noexcept;
// Column-major coefficients. The row-vector source sees their transpose;
// P5 alone applies the declared CTAB register packing.
[[nodiscard]] Matrix multiply(const Matrix& left, const Matrix& right) noexcept;
// D3D right-handed [0,w] depth (the view looks along its -z), before the wrapper's target-depth conversion.
[[nodiscard]] std::optional<Matrix> source_projection(const FixedCamera& camera) noexcept;
void write_route_report(std::ostream& output, bool enabled, std::size_t uploaded,
    std::size_t approximated, std::size_t refused, std::size_t missing_green, std::size_t late_compiles = 0U,
    std::size_t late_refusals = 0U, std::size_t second_materials = 0U,
    std::size_t second_meshes = 0U);
// colorization: the program's Colorization parameter is not a float3 or float4 colour, which the per-entity team colour
// cannot fill. changing_state: see Program::changing_state.
enum class ProviderRefusal { none, fog_variant, colorization, vertex_attributes, skinning, changing_state, bone_weights };
[[nodiscard]] ProviderRefusal provider_refusal(const Program& program, bool fog_enabled, bool palette_skinned = false) noexcept;
[[nodiscard]] ProviderRefusal surface_refusal(const Program& program, bool fog_enabled, const assets::Submesh& surface) noexcept;
// The reason text of a refusal; empty for none.
[[nodiscard]] std::string_view provider_refusal_text(ProviderRefusal refusal) noexcept;
// An assembled program that the renderer refuses for every surface becomes a failure, so that its effect is refused at the
// activation like any other.
[[nodiscard]] core::Result<Program> drawable(core::Result<Program> assembled);
// SAC-15: an effect that was admitted and is refused for a surface. Counts it with the generation's refused effects and returns
// the one log line that names it; empty when it was named before.
[[nodiscard]] std::string late_refusal(const shader_activation::Generation& generation, std::string_view shader, const core::Diagnostic& refusal);
struct Surface;
// SAC-37: the one log line for a surface that is drawn with a lower technique than the best admitted one of its effect; empty
// when it is drawn with the best one, or when this technique of the effect was named before.
[[nodiscard]] std::string lower_technique(const shader_activation::Generation& generation, std::string_view shader, const Surface& surface);
struct TextureRequest final { std::string uniform, resource; };
// The reserved resource names of the two unset texels (UMT-03). No asset path can spell them (':' is no path character).
// The texture provider of bind() receives them like any declared name and answers with a one-texel image.
inline constexpr std::string_view unset_white = "eawr:unset-white", unset_black_opaque = "eawr:unset-black";
inline constexpr std::string_view cloud_layer = "shared:map-clouds";
// The texel (RGBA8) of a reserved name, else nothing.
[[nodiscard]] std::optional<std::array<std::uint8_t, 4U>> unset_texel_value(std::string_view resource) noexcept;
// Providers return an existing resolved resource identity, never a replacement
// for an absent image. They run during surface preparation, outside draw.
// Borrowed for one bind() call. Store the callable itself when reusing it;
// this view neither allocates nor extends a lambda's lifetime.
template<class Input, class Value = std::string> class ResourceLookup final {
public:
    ResourceLookup() = default;
    template<class Callable> ResourceLookup(const Callable& callable)
        : context_(std::addressof(callable)), invoke_([](const void* context, Input value) -> std::optional<Value> {
            return (*static_cast<const Callable*>(context))(value);
        }) {}
    [[nodiscard]] explicit operator bool() const noexcept { return invoke_ != nullptr; }
    [[nodiscard]] std::optional<Value> operator()(Input value) const {
        return invoke_ ? invoke_(context_, value) : std::nullopt;
    }
private:
    const void* context_{};
    std::optional<Value> (*invoke_)(const void*, Input){};
};
using ResolveTexture = ResourceLookup<std::string_view>;
using EngineTexture = ResourceLookup<shader_bindings::EngineInput>;
// Called before each admitted variant is tried: a value refuses that variant for this surface. A caller whose lookups keep
// state per surface resets it here.
using Qualify = ResourceLookup<const Program&, core::Diagnostic>;
struct NumericOverride final {
    std::size_t parameter{}, count{};
    assets::EffectValueKind kind{};
    std::array<std::uint32_t, 4U> words{};
};
struct Surface final {
    std::shared_ptr<const shader_activation::Generation> generation;
    const Program* program{};
    Instance instance;
    std::vector<TextureRequest> textures;
    std::vector<NumericOverride> overrides;
    std::vector<shader_evaluation::ParameterInput> inputs;
    // Per-entity team colour scratch (Program::colorization): `inputs` plus the colour, rebuilt on each update; reserved at bind.
    std::vector<shader_evaluation::ParameterInput> coloured;
    std::array<std::uint32_t, 4U> colour_words{};
    std::uint64_t technique{};                   // the technique this surface is drawn with
    std::optional<core::Diagnostic> passed_over; // why the effect's best admitted variant does not suit this surface
    Surface(std::shared_ptr<const shader_activation::Generation> owner, const Program& value)
        : generation(std::move(owner)), program(&value), instance(make_instance(value)) {}
    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    Surface(Surface&&) noexcept = default;
    Surface& operator=(Surface&&) noexcept = default;
    // Reuses all numeric buffers. Missing current providers invalidate the
    // complete surface; callers must select the explicit fallback.
    // `colorization` is the entity's stored 0..1 team colour (alpha one): it replaces the Colorization parameter when
    // the program has one. Without it the authored value, else the effect's declared default, stays; it never
    // invents a colour.
    [[nodiscard]] core::Result<void> update(std::span<const shader_evaluation::EngineInput> current,
        const std::optional<std::array<float, 3U>>& colorization = {});
};
// S-37: calculates a bound surface with the environment's fog pair, `evaluate(pair)`. An effect may be unable to calculate with
// the range of an environment that comes during a battle. Then it is calculated once more with `usable`, the last pair that
// worked for the surface; nothing else is old. The present pair is always tried first. `refused` says why it was not used. When
// the other pair does not help either, the first error stands: the fault lies elsewhere.
using FogPair = std::array<std::uint32_t, 4U>;
template<class Evaluate> [[nodiscard]] core::Result<void> with_fog_pair(const FogPair& present, FogPair& usable, const Evaluate& evaluate,
    std::optional<core::Diagnostic>& refused) {
    refused.reset();
    auto result = evaluate(present);
    if (result) {
        usable = present;
        return result;
    }
    if (usable == present) return result;
    auto again = evaluate(usable);
    if (!again) return result;
    refused = result.error();
    return again;
}
// Called for a variant that has been bound, with the values it is drawn with: a value refuses it like Qualify does.
using Accept = ResourceLookup<const Surface&, core::Diagnostic>;
// Same canonical identity as the activation inventory, including subdirectories.
[[nodiscard]] core::Result<std::string> effect_identity(std::string_view shader);
// The same for many names or mounted paths: sorted, each once. One that is no identity is left out.
[[nodiscard]] std::vector<std::string> effect_identities(std::span<const std::string> shaders);
// CEV-11: the effect of `generation` that a surface's name means: the identity of the mounted file, with its folder. The name's own
// identity when the generation has no such file. Every question about a surface's effect starts here.
[[nodiscard]] core::Result<std::string> mounted_identity(const shader_activation::Generation& generation, std::string_view shader);
// Null generation or absent admitted effect returns an empty success: the
// existing route applies. The admitted variants are tried in selection order and
// the first one that qualifies and binds wins; when none does, the highest
// variant's named failure is returned. This API has no compiler or cache and
// cannot translate late.
[[nodiscard]] core::Result<std::unique_ptr<Surface>> bind(
    std::shared_ptr<const shader_activation::Generation> generation, std::string_view shader,
    std::span<const assets::MaterialParameter> parameters,
    std::span<const shader_evaluation::EngineInput> current,
    const ResolveTexture& resolve, const EngineTexture& engine = {},
    std::span<const MaterialBinding> overrides = {}, const Qualify& qualify = {}, const Accept& accept = {});
} // namespace eawr::presentation::shader_material::routing
