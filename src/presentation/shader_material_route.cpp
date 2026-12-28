#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include "eawr/presentation/shader_translation_report.hpp"
#include "eawr/assets/effect_file.hpp"
#include "eawr/vfs/vfs.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <ostream>
#include <type_traits>

namespace eawr::presentation::shader_material::routing {
namespace {
core::Diagnostic problem(std::string_view message) {
    return {.code = "EAWR-SHADER-ROUTE-0001", .message = std::string(message),
        .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
}
const assets::MaterialParameter* parameter(std::span<const assets::MaterialParameter> values,
    std::string_view name, bool& duplicate) {
    const assets::MaterialParameter* found{};
    for (const auto& value : values) if (value.name == name) {
        if (found) duplicate = true;
        found = &value;
    }
    return found;
}
// S-35: an authored value reaches a declared parameter the way the original's generic value setter hands it to the effect: the
// authored bytes are copied raw (no int/float conversion), and only the first declared bytes are kept when more were authored.
// Fewer authored bytes than declared are rejected by that setter and the declared default stays; that is no surface refusal.
enum class NumericResult { applied, default_kept, refused };
NumericResult numeric(const assets::MaterialParameter& source, const ParameterRecipe& recipe, NumericOverride& out) {
    if (static_cast<std::size_t>(source.kind) != source.value.index()) return NumericResult::refused;
    std::array<std::uint32_t, 4U> authored{};
    std::size_t authored_words{};
    bool text = false;
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::string>) text = true;
        else if constexpr (std::is_same_v<T, std::int32_t>) { authored[0U] = std::bit_cast<std::uint32_t>(value); authored_words = 1U; }
        else if constexpr (std::is_same_v<T, float>) { authored[0U] = std::bit_cast<std::uint32_t>(value); authored_words = 1U; }
        else {
            authored[0U] = std::bit_cast<std::uint32_t>(value.x); authored[1U] = std::bit_cast<std::uint32_t>(value.y);
            authored[2U] = std::bit_cast<std::uint32_t>(value.z);
            authored_words = std::is_same_v<T, assets::Vec3f> ? 3U : 4U;
            if constexpr (std::is_same_v<T, assets::Vec4f>) authored[3U] = std::bit_cast<std::uint32_t>(value.w);
        }
    }, source.value);
    const auto kind = recipe.shape.kind;
    if (text || (kind != assets::EffectValueKind::boolean && kind != assets::EffectValueKind::integer
        && kind != assets::EffectValueKind::floating)) return NumericResult::refused;
    const auto declared = std::uint64_t{recipe.shape.rows} * recipe.shape.columns * recipe.shape.elements;
    if (declared == 0U || authored_words < declared) return NumericResult::default_kept;
    out.parameter = recipe.parameter;
    out.kind = kind;
    out.count = static_cast<std::size_t>(declared);
    for (std::size_t word = 0U; word < out.count; ++word) {
        out.words[word] = authored[word];
        // The evaluator's domains, not a retail rule: a non-finite float or a boolean word beyond zero/one cannot be evaluated.
        if (kind == assets::EffectValueKind::floating && !std::isfinite(std::bit_cast<float>(authored[word]))) return NumericResult::refused;
        if (kind == assets::EffectValueKind::boolean && authored[word] > 1U) return NumericResult::refused;
    }
    return NumericResult::applied;
}
} // namespace
std::optional<std::uint32_t> recognized_pci_vendor(std::string_view name) noexcept {
    constexpr std::array<std::pair<std::string_view, std::uint32_t>, 10U> vendors{{
        {"AMD", 0x1002U}, {"ImgTec", 0x1010U}, {"Apple", 0x106bU}, {"NVIDIA", 0x10deU},
        {"ARM", 0x13b5U}, {"Microsoft", 0x1414U}, {"Qualcomm", 0x5143U}, {"Intel", 0x8086U},
        {"ATI Technologies Inc.", 0x1002U}, {"NVIDIA Corporation", 0x10deU}}};
    for (const auto& [vendor, id] : vendors) if (name == vendor) return id;
    return {};
}
std::optional<std::array<std::uint8_t, 4U>> unset_texel_value(const std::string_view resource) noexcept {
    if (resource == unset_white) return std::array<std::uint8_t, 4U>{255U, 255U, 255U, 255U};
    if (resource == unset_black_opaque) return std::array<std::uint8_t, 4U>{0U, 0U, 0U, 255U};
    return {};
}
namespace {
// The team colour fills a float3 or float4 colour (rows one, a single element); a declared alpha is one.
bool colorization_shape(const shader_bindings::NumericShape& shape) noexcept {
    return shape.kind == assets::EffectValueKind::floating && shape.rows == 1U && shape.elements == 1U
        && (shape.columns == 3U || shape.columns == 4U);
}
} // namespace
ProviderRefusal provider_refusal(const Program& program, bool fog_enabled, bool palette_skinned) noexcept {
    if (fog_enabled && program.fog_of_war == Program::FogOfWar::unavailable) return ProviderRefusal::fog_variant;
    if (palette_skinned && !program.posed_bones) return ProviderRefusal::skinning;
    const auto carried = shader_material::carried_vertex_semantics
        | (program.clump_centres ? shader_material::vertex_semantic_bit(shader_material::usage_texcoord, 1U) : 0U);
    if (program.vertex_semantics & ~carried) return ProviderRefusal::vertex_attributes;
    if (std::any_of(program.parameters.begin(), program.parameters.end(), [](const auto& value) {
        return value.name == colorization_parameter && !colorization_shape(value.shape); })) return ProviderRefusal::colorization;
    if (program.changing_state) return ProviderRefusal::changing_state;
    return ProviderRefusal::none;
}
ProviderRefusal surface_refusal(const Program& program, bool fog_enabled, const assets::Submesh& surface) noexcept {
    const auto refusal = provider_refusal(program, fog_enabled, !surface.skin_bones.empty());
    if (refusal != ProviderRefusal::none || !program.weighted_bones) return refusal;
    // SAC-35. Check once at material binding, also for a deferred surface. The palette
    // cannot supply a missing fraction of the translation of the object's origin.
    if (surface.skin_bones.empty() || surface.vertices.empty()) return ProviderRefusal::bone_weights;
    for (const auto& vertex : surface.vertices) {
        double sum{};
        for (const float weight : vertex.bone_weights) {
            if (!std::isfinite(weight) || weight < 0.0F) return ProviderRefusal::bone_weights;
            sum += weight;
        }
        if (std::abs(sum - 1.0) > 1e-6) return ProviderRefusal::bone_weights;
    }
    return ProviderRefusal::none;
}
std::string_view provider_refusal_text(const ProviderRefusal refusal) noexcept {
    switch (refusal) {
    case ProviderRefusal::none: return {};
    case ProviderRefusal::fog_variant: return "the program has no free sampler for the fog of war stage";
    case ProviderRefusal::colorization: return "the Colorization parameter is not a float3 or float4 colour the per-entity team colour can fill";
    case ProviderRefusal::vertex_attributes: return "authored vertex vectors, colour or secondary UV payload is not qualified for native materials";
    case ProviderRefusal::skinning: return "a mesh with moving bones has an effect that does not pose its vertices";
    case ProviderRefusal::bone_weights: return "the surface needs four bone weights per vertex that sum to one";
    case ProviderRefusal::changing_state: return "a render state depends on a value that can change after the upload";
    }
    return "unknown";
}
core::Result<Program> drawable(core::Result<Program> assembled) {
    if (!assembled) return assembled;
    const auto refusal = provider_refusal(assembled.value(), false);
    if (refusal == ProviderRefusal::none) return assembled;
    return core::Result<Program>::failure({.code = std::string(refusal == ProviderRefusal::changing_state ? diagnostic_codes::state
            : refusal == ProviderRefusal::vertex_attributes ? diagnostic_codes::semantic : diagnostic_codes::interface_mismatch),
        .message = std::string(provider_refusal_text(refusal)), .logical_path = assembled.value().vertex.updates.source.logical_path,
        .line = {}, .column = {}, .source_id = {}});
}
std::string late_refusal(const shader_activation::Generation& generation, const std::string_view shader, const core::Diagnostic& refusal) {
    const auto identity = mounted_identity(generation, shader);
    if (!generation.late_refusals->insert(identity ? identity.value() : std::string(shader)).second) return {};
    return shader_report::escaped(std::string(shader) + ": a surface is not translated (" + refusal.message
        + "); the game's own shader draws it when there is one");
}
std::string lower_technique(const shader_activation::Generation& generation, const std::string_view shader, const Surface& surface) {
    if (!surface.passed_over) return {};
    const auto identity = mounted_identity(generation, shader);
    const auto* best = identity ? find(generation, identity.value()) : nullptr;
    if (!best || best->technique == surface.technique) return {}; // another state of the same technique
    if (!generation.lower_techniques->insert(identity.value() + '\n' + std::to_string(surface.technique)).second) return {};
    const auto effect = std::find_if(generation.effects.begin(), generation.effects.end(),
        [&](const auto& item) { return item.input.effect == identity.value(); });
    return shader_report::escaped(shader) + ": a surface is drawn with the technique "
        + shader_activation::technique_label(*effect, surface.technique) + ", not with " + shader_activation::technique_label(*effect, best->technique)
        + " (" + shader_report::escaped(surface.passed_over->message) + ")";
}
void write_route_report(std::ostream& output, bool enabled, std::size_t uploaded,
    std::size_t approximated, std::size_t refused, std::size_t missing_green, std::size_t late_compiles, std::size_t late_refusals,
    std::size_t second_materials, std::size_t second_meshes) {
    if (!enabled) return;
    output << "  \"shader_translation\":{\"selection_policy\":\"desktop-ST-O1\",\"uploaded\":" << uploaded
        << ",\"approximated\":" << approximated << ",\"refused\":" << refused
        << ",\"missing_green\":" << missing_green << ",\"late_compiles\":" << late_compiles
        << ",\"late_refusals\":" << late_refusals << ",\"second_materials\":" << second_materials
        << ",\"second_meshes\":" << second_meshes << "},\n";
}
std::array<float, 4U> grass_wind(const std::array<float, 3U> render_wind) noexcept {
    // Undo the scene's (x, y, z) -> (x, z, -y) before normalizing.
    const std::array wind{render_wind[0], -render_wind[2], render_wind[1]};
    const float speed = std::hypot(wind[0], wind[1], wind[2]);
    if (!(speed > 0.0F) || !std::isfinite(speed)) return {};
    return {wind[0] / speed, wind[1] / speed, wind[2] / speed, speed};
}
Matrix multiply(const Matrix& left, const Matrix& right) noexcept {
    Matrix result{};
    for (std::size_t column = 0U; column < 4U; ++column) for (std::size_t row = 0U; row < 4U; ++row)
        for (std::size_t item = 0U; item < 4U; ++item) result[column * 4U + row] += left[item * 4U + row] * right[column * 4U + item];
    return result;
}
std::optional<Matrix> source_projection(const FixedCamera& camera) noexcept {
    if (!camera.width || !camera.height || !(camera.near_plane > 0.0F) || !(camera.far_plane > camera.near_plane)
        || !std::isfinite(camera.far_plane) || !(camera.vertical_fov_degrees > 0.0F && camera.vertical_fov_degrees < 180.0F)) return {};
    const auto focal = 1.0F / std::tan(camera.vertical_fov_degrees * 0.008726646259971648F);
    Matrix projection{};
    projection[0U] = focal * static_cast<float>(camera.height) / static_cast<float>(camera.width);
    projection[5U] = focal; projection[10U] = camera.far_plane / (camera.near_plane - camera.far_plane);
    projection[11U] = -1.0F; projection[14U] = camera.near_plane * projection[10U];
    if (std::any_of(projection.begin(), projection.end(), [](float value) { return !std::isfinite(value); })) return {};
    return projection;
}
core::Result<std::string> effect_identity(std::string_view shader) {
    if (shader.empty() || shader.size() > 4096U)
        return core::Result<std::string>::failure(problem("effect identity is empty or exceeds its budget"));
    auto canonical = vfs::canonicalize(shader);
    if (!canonical) return core::Result<std::string>::failure(canonical.error());
    auto name = std::move(canonical).value();
    if (!name.starts_with("data/")) name.insert(0U, "data/art/shaders/");
    if (name.ends_with(".fxo")) name.resize(name.size() - 4U);
    else if (name.ends_with(".fx")) name.resize(name.size() - 3U);
    if (name.size() > 4096U || name == "data/art/shaders/")
        return core::Result<std::string>::failure(problem("canonical effect identity is empty or exceeds its budget"));
    return core::Result<std::string>::success(std::move(name));
}
std::vector<std::string> effect_identities(const std::span<const std::string> shaders) {
    std::vector<std::string> result;
    result.reserve(shaders.size());
    for (const auto& shader : shaders) if (auto identity = effect_identity(shader)) result.push_back(std::move(identity).value());
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}
core::Result<std::string> mounted_identity(const shader_activation::Generation& generation, const std::string_view shader) {
    // The generation holds the files of the mount, so the first place it has is the file the name means.
    for (std::string& path : assets::effect_file_candidates(shader)) {
        const bool compiled = path.ends_with(".fxo");
        path.resize(path.rfind('.'));
        const auto found = std::lower_bound(generation.effects.begin(), generation.effects.end(), path,
            [](const auto& item, const std::string& name) { return item.input.effect < name; });
        if (found != generation.effects.end() && found->input.effect == path
            && found->input.form == (compiled ? shader_report::SelectedForm::compiled : shader_report::SelectedForm::source))
            return core::Result<std::string>::success(std::move(path));
    }
    return effect_identity(shader);
}
core::Result<void> Surface::update(std::span<const shader_evaluation::EngineInput> current,
    const std::optional<std::array<float, 3U>>& colorization) {
    if (!colorization || !program->colorization) return shader_material::update(*program, {inputs, current}, instance);
    const auto recipe = std::find_if(program->parameters.begin(), program->parameters.end(),
        [&](const ParameterRecipe& item) { return item.parameter == *program->colorization; });
    // A refused colour invalidates the whole surface like a missing provider: the entity is hidden, never drawn stale.
    if (recipe == program->parameters.end() || !colorization_shape(recipe->shape)) {
        instance.valid = false;
        return core::Result<void>::failure(problem("surface Colorization parameter cannot take a team colour"));
    }
    if (std::any_of(colorization->begin(), colorization->end(), [](float value) { return !std::isfinite(value); })) {
        instance.valid = false;
        return core::Result<void>::failure(problem("surface team colour is not finite"));
    }
    for (std::size_t channel = 0U; channel < 3U; ++channel) colour_words[channel] = std::bit_cast<std::uint32_t>((*colorization)[channel]);
    colour_words[3U] = std::bit_cast<std::uint32_t>(1.0F);
    const shader_evaluation::ParameterInput colour{recipe->parameter,
        {assets::EffectValueKind::floating, {colour_words.data(), recipe->shape.columns}}};
    coloured.assign(inputs.begin(), inputs.end());
    const auto existing = std::find_if(coloured.begin(), coloured.end(),
        [&](const auto& item) { return item.parameter == recipe->parameter; });
    if (existing != coloured.end()) *existing = colour;
    else coloured.push_back(colour);
    return shader_material::update(*program, {coloured, current}, instance);
}
namespace {
core::Result<std::unique_ptr<Surface>> bind_variant(std::shared_ptr<const shader_activation::Generation> generation,
    const Resident& resident, std::span<const assets::MaterialParameter> parameters,
    std::span<const shader_evaluation::EngineInput> current, const ResolveTexture& resolve, const EngineTexture& engine,
    std::span<const MaterialBinding> overrides) {
    using Result = core::Result<std::unique_ptr<Surface>>;
    if (parameters.size() > 4096U || overrides.size() > 4096U) return Result::failure(problem("surface parameter budget exceeded"));
    for (const auto& value : parameters) {
        const auto* text = std::get_if<std::string>(&value.value);
        if (value.name.size() > 4096U || (text && text->size() > 4096U))
            return Result::failure(problem("surface parameter identifier budget exceeded"));
    }
    auto surface = std::make_unique<Surface>(std::move(generation), resident.program);
    surface->overrides.reserve(resident.program.parameters.size());
    for (const auto& recipe : resident.program.parameters) {
        bool duplicate{};
        const auto* value = parameter(parameters, recipe.name, duplicate);
        if (duplicate) return Result::failure(problem("surface has duplicate used numeric parameters"));
        const MaterialBinding* replacement{};
        for (const auto& binding : overrides) if (binding.name == recipe.name) {
            if (replacement) return Result::failure(problem("surface has duplicate used runtime overrides"));
            replacement = &binding;
        }
        std::optional<assets::MaterialParameter> runtime;
        if (replacement) {
            runtime = assets::MaterialParameter{replacement->name,
                static_cast<assets::ParameterKind>(replacement->value.index()), replacement->value};
            value = &*runtime;
        }
        if (!value) continue;
        NumericOverride override_value;
        const auto applied = numeric(*value, recipe, override_value);
        // A narrower authored value is rejected like the original's setter does: the declared default stays and the surface binds.
        if (applied == NumericResult::default_kept) continue;
        if (applied == NumericResult::refused) {
            // Name the parameter and both shapes: the probe and the unit viewer print this text.
            return Result::failure(problem("surface numeric parameter " + recipe.name + " has an unusable authored value (authored kind "
                + std::to_string(static_cast<int>(value->kind)) + ", declared " + std::to_string(recipe.shape.rows) + "x"
                + std::to_string(recipe.shape.columns) + "x" + std::to_string(recipe.shape.elements) + ")"));
        }
        surface->overrides.push_back(override_value);
    }
    // Build borrows only after storage reaches its final size. Moving Surface
    // transfers vector buffers; copying it is forbidden.
    surface->inputs.reserve(surface->overrides.size());
    if (resident.program.colorization) surface->coloured.reserve(surface->overrides.size() + 1U);
    for (const auto& value : surface->overrides)
        surface->inputs.push_back({value.parameter, {value.kind, {value.words.data(), value.count}}});
    // Refuse missing numeric providers before decoding any effect images.
    if (auto updated = surface->update(current); !updated) return Result::failure(updated.error());
    for (const auto& texture : resident.program.textures) {
        // The live grid is bound by the scene's fog consumer, never loaded as an image.
        if (texture.engine == shader_bindings::EngineInput::fog_texture
            && resident.program.fog_of_war == Program::FogOfWar::sampled) continue;
        std::string declared = texture.default_name;
        if (texture.engine) {
            const auto resource = engine ? engine(*texture.engine) : std::nullopt;
            if (!resource || resource->empty()) return Result::failure(problem("surface engine texture provider is unavailable"));
            declared = *resource;
        } else if (!texture.parameter.empty()) {
            bool duplicate{};
            const bool declared_default = !declared.empty();
            if (const auto* value = parameter(parameters, texture.parameter, duplicate)) {
                const auto* name = std::get_if<std::string>(&value->value);
                if (!name || value->kind != assets::ParameterKind::texture)
                    return Result::failure(problem("surface texture parameter has an incompatible type"));
                declared = *name;
            } else if (!declared_default) {
                // UMT-01..03: the material does not mention the parameter, so the original binds no texture and the stage
                // reads the fixed texel of its shader model. A material that names a texture which is missing still refuses.
                if (texture.unset == UnsetTexel::white) declared = unset_white;
                else if (texture.unset == UnsetTexel::black_opaque) declared = unset_black_opaque;
            }
            if (duplicate) return Result::failure(problem("surface has duplicate used texture parameters"));
        }
        const bool shared = texture.engine == shader_bindings::EngineInput::cloud_texture && declared == cloud_layer;
        const auto resource = shared ? std::optional{declared} : resolve && !declared.empty() ? resolve(declared) : std::nullopt;
        if (!resource || resource->empty()) return Result::failure(problem("surface texture resource is unavailable"));
        if (!shared) surface->textures.push_back({texture.uniform, *resource});
        const auto binding = std::find_if(surface->instance.material.bindings.begin(), surface->instance.material.bindings.end(),
            [&](const auto& value) { return value.name == texture.uniform; });
        if (binding == surface->instance.material.bindings.end()) return Result::failure(problem("surface sampler binding is absent"));
        binding->value = *resource;
    }
    return Result::success(std::move(surface));
}
} // namespace

core::Result<std::unique_ptr<Surface>> bind(std::shared_ptr<const shader_activation::Generation> generation,
    std::string_view shader, std::span<const assets::MaterialParameter> parameters,
    std::span<const shader_evaluation::EngineInput> current, const ResolveTexture& resolve, const EngineTexture& engine,
    std::span<const MaterialBinding> overrides, const Qualify& qualify, const Accept& accept) {
    using Result = core::Result<std::unique_ptr<Surface>>;
    if (!generation) return Result::success({});
    const auto identity = mounted_identity(*generation, shader);
    if (!identity) return Result::failure(identity.error());
    std::optional<core::Diagnostic> highest;
    for (std::size_t rank = 0U;; ++rank) {
        const auto* resident = find(*generation, identity.value(), rank);
        if (!resident) break;
        if (qualify) {
            if (auto refused = qualify(resident->program)) {
                if (!highest) highest = std::move(refused);
                continue;
            }
        }
        auto bound = bind_variant(generation, *resident, parameters, current, resolve, engine, overrides);
        if (bound) {
            auto refused = accept ? accept(*bound.value()) : std::nullopt;
            if (!refused) {
                bound.value()->technique = resident->technique; bound.value()->passed_over = std::move(highest);
                return bound;
            }
            if (!highest) highest = std::move(refused);
        } else if (!highest) highest = bound.error();
    }
    if (highest) return Result::failure(std::move(*highest));
    return Result::success({});
}
} // namespace eawr::presentation::shader_material::routing
