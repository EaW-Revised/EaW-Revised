#include "renderer_internal.hpp"
#include "eawr/assets/geometry_stripped.hpp"
#include "eawr/presentation/lighting/lighting.hpp"
#include "eawr/presentation/shader_material_route.hpp"
#include "eawr/presentation/shader_material_activation.hpp"
#include <bit>
#include <cmath>

namespace eawr::presentation::godot_backend {
namespace {
namespace route = shader_material::routing;
using Engine = shader_bindings::EngineInput;
using Matrix = route::Matrix;
// The engine inputs one translated surface is evaluated with. Only the words written through add() are ever read, so the
// storage is left uninitialised: the per-instance cost is the values actually added, not the capacity.
struct Current final {
    std::array<std::array<std::uint32_t, 16U>, 16U> words;
    std::array<shader_evaluation::EngineInput, 24U> inputs;
    std::size_t count{}, owned{};
    void add(Engine input, std::span<const float> value) {
        if (count == inputs.size() || owned == words.size() || value.size() > words[0U].size()
            || std::any_of(value.begin(), value.end(), [](float item) { return !std::isfinite(item); })) return;
        auto& storage = words[owned++];
        for (std::size_t i = 0U; i < value.size(); ++i) storage[i] = std::bit_cast<std::uint32_t>(value[i]);
        inputs[count] = {input, {assets::EffectValueKind::floating, {storage.data(), value.size()}}}; ++count;
    }
    // A scene-domain input: the words live in the renderer's per-frame block and are referenced, not copied.
    void add_shared(Engine input, std::span<const std::uint32_t> value) {
        if (count == inputs.size()) return;
        inputs[count] = {input, {assets::EffectValueKind::floating, value}}; ++count;
    }
    std::span<const shader_evaluation::EngineInput> values() const { return {inputs.data(), count}; }
};
Matrix matrix(const Transform3D& transform) {
    Matrix value{};
    for (int column = 0; column < 3; ++column) {
        const auto axis = transform.basis.get_column(column);
        for (int row = 0; row < 3; ++row) value[static_cast<std::size_t>(column * 4 + row)] = static_cast<float>(axis[row]);
    }
    value[12U] = static_cast<float>(transform.origin.x); value[13U] = static_cast<float>(transform.origin.y);
    value[14U] = static_cast<float>(transform.origin.z); value[15U] = 1.0F; return value;
}
bool invertible(const Transform3D& value) {
    const auto determinant = value.basis.determinant(); return determinant != 0 && std::isfinite(determinant);
}
// The sun's world vector toward the light in the source basis (the basis the translated materials run in), or nothing before
// a translation holds one.
void current(Current& output, const FixedCamera& camera, const Transform3D& camera_render, const Transform3D& object_render,
    const std::array<float, 3U>& sun_toward) {
    Basis source_to_render;
    source_to_render.set_column(0, Vector3(1, 0, 0)); source_to_render.set_column(1, Vector3(0, 0, -1));
    source_to_render.set_column(2, Vector3(0, 1, 0));
    const Transform3D basis(source_to_render, Vector3());
    const Transform3D camera_basis(Basis(Vector3(1, 0, 0), Vector3(0, 1, 0), Vector3(0, 0, -1)), Vector3());
    const auto world = basis.affine_inverse() * object_render * basis;
    output.add(Engine::world, matrix(world));
    if (invertible(world)) {
        const auto inverse = matrix(world.affine_inverse());
        output.add(Engine::world_inverse, inverse);
        // DIR_LIGHT_OBJ_VEC_0 (S-38): the sun vector through the model inverse, normalized.
        output.add(Engine::sun_object_direction,
            lighting::object_space_light_vector({sun_toward[0], sun_toward[1], sun_toward[2]}, inverse));
    }
    const auto eye = basis.affine_inverse().xform(camera_render.origin);
    const std::array eye_value{static_cast<float>(eye.x), static_cast<float>(eye.y), static_cast<float>(eye.z), 1.0F};
    output.add(Engine::eye_position, eye_value);
    if (invertible(world)) {
        const auto local_eye = world.affine_inverse().xform(eye);
        const std::array value{static_cast<float>(local_eye.x), static_cast<float>(local_eye.y), static_cast<float>(local_eye.z), 1.0F};
        output.add(Engine::eye_object_position, value);
    }
    if (!invertible(camera_render)) return;
    const auto view = camera_basis * camera_render.affine_inverse() * basis;
    const auto world_view = view * world;
    output.add(Engine::view, matrix(view)); output.add(Engine::view_inverse, matrix(view.affine_inverse()));
    output.add(Engine::world_view, matrix(world_view));
    if (invertible(world_view)) output.add(Engine::world_view_inverse, matrix(world_view.affine_inverse()));
    const auto projection = route::source_projection(camera);
    if (!projection) return;
    output.add(Engine::projection, *projection);
    output.add(Engine::view_projection, route::multiply(*projection, matrix(view)));
    output.add(Engine::world_view_projection, route::multiply(*projection, matrix(world_view)));
    // The source uses row-vector matrices. Column-major render coefficients
    // are the logical row order of their transpose; P5 owns CTAB packing.
    // Unsourced lighting/fog/clock/skin inputs remain absent and refuse.
}
Variant numeric_value(const assets::ParameterValue& source) {
    Variant result;
    std::visit([&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, float>) result = value;
        else if constexpr (std::is_same_v<T, assets::Vec3f>) result = Vector3(value.x, value.y, value.z);
        else if constexpr (std::is_same_v<T, assets::Vec4f>) result = Vector4(value.x, value.y, value.z, value.w);
    }, source); return result;
}
bool same_surface(const route::Surface& left, const route::Surface& right) {
    if (left.program != right.program || left.overrides.size() != right.overrides.size()
        || left.textures.size() != right.textures.size()) return false;
    for (std::size_t i = 0U; i < left.overrides.size(); ++i) {
        const auto& a = left.overrides[i]; const auto& b = right.overrides[i];
        if (a.parameter != b.parameter || a.count != b.count || a.kind != b.kind || a.words != b.words) return false;
    }
    for (std::size_t i = 0U; i < left.textures.size(); ++i)
        if (left.textures[i].uniform != right.textures[i].uniform || left.textures[i].resource != right.textures[i].resource) return false;
    return true;
}
} // namespace
struct GodotRenderer::Impl::TranslationState final {
    struct Prepared final {
        std::shared_ptr<route::Surface> surface;
        std::vector<StringName> material_names, instance_names;
    };
    std::shared_ptr<const shader_activation::Generation> generation;
    ShaderTextureResolver textures;
    FixedCamera camera;
    std::map<sim::AssetId, Prepared> surfaces;
    TranslationWork work;
    // Scene-domain inputs, written once per frame by the viewer and referenced by every surface evaluated that frame.
    // TIME: the scene effect clock in seconds (the value the hand adapters read as eawr_effect_time). A scene's clock
    // starts at 0 (legacy #3824, W-01), so a surface bound before the first set_effect_clock call sees 0 s.
    std::array<std::uint32_t, 1U> clock{};
    // The one writer that owns the clock for this generation (its address; never dereferenced) and whether a disagreeing
    // second writer was reported.
    const void* clock_writer{};
    bool clock_conflict_reported{};
    // FOG_VALS: the environment's two fog constants (S-37), then two lanes no installed effect reads. A scene without fog,
    // a disabled fog and an unusable range keep the neutral constants (0, 1): the effect's fog factor is then exactly 1.
    std::array<std::uint32_t, 4U> fog{std::bit_cast<std::uint32_t>(0.0F), std::bit_cast<std::uint32_t>(1.0F), 0U, 0U};
    // Scene lighting in the source basis (S-38), rewritten whenever the scene sets its lighting and referenced by every
    // surface: DIR_LIGHT_VEC_0 (toward the sun, w = 0), DIR_LIGHT_SPECULAR_0 (rgb, 0), DIR_LIGHT_DIFFUSE_0 and GLOBAL_AMBIENT (rgb, 1), SPH_LIGHT_ALL and SPH_LIGHT_FILL
    // (red, green, blue 4x4 irradiance matrices each), and the sun vector as floats for the per-object vector.
    std::array<std::uint32_t, 4U> sun_vec{}, sun_specular{}, sun_diffuse{}, ambient{};
    std::array<std::uint32_t, 48U> sph_all{}, sph_fill{};
    std::array<float, 3U> sun_toward{0.0F, 1.0F, 0.0F};
};
// LIGHT_SCALE of a drawn object: its own light-scale record RGB (set_light_scale, the same record the hand adapters read as
// eawr_unit_light_scale) and alpha 1. The record is (1, 1, 1, 1) when the object has none (A-13).
void add_light_scale(Current& output, const std::array<float, 3U>& rgb) {
    output.add(Engine::light_scale, std::array{rgb[0], rgb[1], rgb[2], 1.0F});
}
void GodotRenderer::Impl::apply_translation_lighting() {
    if (!translation_) return;
    // The scene's lighting is in the render basis (the hand adapters' basis); the translated materials run in the source
    // basis, so it converts back once here, never per surface. Before the first set_lighting the hand adapters keep the
    // frozen P0 hemisphere constants, and so do the translated ones.
    GodotRenderer::LightingState state;
    if (lighting_) state = *lighting_;
    else {
        const auto all = lighting::hemisphere_matrices(), fill = lighting::hemisphere_fill_matrices();
        for (std::size_t channel = 0U; channel < 3U; ++channel) { state.sph[channel] = all.rgb[channel]; state.sph_fill[channel] = fill.rgb[channel]; }
        state.sun_diffuse = lighting::hemisphere_directional;
        state.toward_light = lighting::hemisphere_light_direction;
        state.specular = lighting::hemisphere_directional;
    }
    const auto words = [](std::span<std::uint32_t> out, const lighting::IrradianceMatrices& matrices) {
        for (std::size_t channel = 0U; channel < 3U; ++channel)
            for (std::size_t i = 0U; i < 16U; ++i) out[channel * 16U + i] = std::bit_cast<std::uint32_t>(matrices.rgb[channel][i]);
    };
    lighting::IrradianceMatrices render_all, render_fill;
    for (std::size_t channel = 0U; channel < 3U; ++channel) { render_all.rgb[channel] = state.sph[channel]; render_fill.rgb[channel] = state.sph_fill[channel]; }
    words(translation_->sph_all, lighting::render_to_source(render_all));
    words(translation_->sph_fill, lighting::render_to_source(render_fill));
    // A unit vector toward the light (R-LIT-01); the P0 constants are not exactly unit, the scene's lighting is.
    const auto length = std::sqrt(state.toward_light[0] * state.toward_light[0] + state.toward_light[1] * state.toward_light[1]
        + state.toward_light[2] * state.toward_light[2]);
    const float scale = length > 0.0F && std::isfinite(length) ? 1.0F / length : 1.0F;
    const auto toward = lighting::render_to_source(lighting::Vec3{state.toward_light[0] * scale, state.toward_light[1] * scale,
        state.toward_light[2] * scale});
    translation_->sun_toward = {toward.x, toward.y, toward.z};
    translation_->sun_vec = {std::bit_cast<std::uint32_t>(toward.x), std::bit_cast<std::uint32_t>(toward.y),
        std::bit_cast<std::uint32_t>(toward.z), 0U};
    // R-LIT-03, R-LIT-05: the sun's diffuse (colour x intensity) and the ambient colour, both with w = 1. The ambient is the one
    // the hand adapters read: the independent ambient override set_ambient_light stores wins over the lighting's.
    const auto& ambient = ambient_ ? *ambient_ : state.ambient;
    translation_->sun_diffuse = {std::bit_cast<std::uint32_t>(state.sun_diffuse[0]), std::bit_cast<std::uint32_t>(state.sun_diffuse[1]),
        std::bit_cast<std::uint32_t>(state.sun_diffuse[2]), std::bit_cast<std::uint32_t>(1.0F)};
    translation_->ambient = {std::bit_cast<std::uint32_t>(ambient[0]), std::bit_cast<std::uint32_t>(ambient[1]),
        std::bit_cast<std::uint32_t>(ambient[2]), std::bit_cast<std::uint32_t>(1.0F)};
    translation_->sun_specular = {std::bit_cast<std::uint32_t>(state.specular[0]), std::bit_cast<std::uint32_t>(state.specular[1]),
        std::bit_cast<std::uint32_t>(state.specular[2]), 0U};
}
template <class State> void add_lighting(Current& output, const State& state) {
    output.add_shared(Engine::sun_direction, state.sun_vec);
    output.add_shared(Engine::sun_specular, state.sun_specular);
    output.add_shared(Engine::sun_diffuse, state.sun_diffuse);
    output.add_shared(Engine::ambient, state.ambient);
    output.add_shared(Engine::sh_all, state.sph_all);
    output.add_shared(Engine::sh_fill, state.sph_fill);
}
void GodotRenderer::Impl::apply_translation_fog() {
    if (!translation_) return;
    translation_->fog = {std::bit_cast<std::uint32_t>(distance_fog_globals_.vals.x),
        std::bit_cast<std::uint32_t>(distance_fog_globals_.vals.y), 0U, 0U};
}
void GodotRenderer::set_shader_generation(std::shared_ptr<const shader_activation::Generation> generation,
    ShaderTextureResolver textures) {
    if (!impl_->resources_.empty()) {
        impl_->diagnostics_.push({.code = "EAWR-SHADER-ROUTE-0002", .message = "shader generation must be installed before surface uploads", .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
        return;
    }
    if (!generation) { impl_->translation_.reset(); return; }
    auto state = std::make_shared<Impl::TranslationState>(); state->generation = std::move(generation);
    state->textures = std::move(textures); impl_->translation_ = std::move(state);
    impl_->apply_translation_fog();
    impl_->apply_translation_lighting();
}
bool GodotRenderer::admitted_shader(std::string_view shader) const {
    if (!impl_->translation_) return false;
    const auto identity = route::effect_identity(shader);
    return identity && shader_material::find(*impl_->translation_->generation, identity.value());
}
GodotRenderer::TranslationWork GodotRenderer::translation_work() const {
    return impl_->translation_ ? impl_->translation_->work : TranslationWork{};
}
bool GodotRenderer::usable_shader(const assets::Submesh& surface) {
    if (!impl_->translation_) return false;
    std::vector<BindingTexture> textures;
    auto prepared = impl_->prepare_translation(surface, textures);
    return prepared && bool(prepared.value());
}
std::string GodotRenderer::shader_refusal(const assets::Submesh& surface) {
    if (!impl_->translation_) return {};
    std::vector<BindingTexture> textures;
    const auto prepared = impl_->prepare_translation(surface, textures);
    return prepared ? std::string{} : prepared.error().code + ": " + prepared.error().message;
}
bool GodotRenderer::shader_translation_enabled() const { return bool(impl_->translation_); }
void GodotRenderer::set_effect_clock(const void* writer, const float seconds) {
    auto& state = impl_->translation_;
    if (!state || !writer || !std::isfinite(seconds)) return;
    const auto words = std::bit_cast<std::uint32_t>(seconds);
    // The first writer of a generation owns the scene clock (one clock per scene, FD-74); another writer that disagrees is
    // refused, so the surfaces never see two clocks alternate within one scene.
    if (!state->clock_writer) state->clock_writer = writer;
    if (state->clock_writer == writer) { state->clock[0U] = words; return; }
    if (words == state->clock[0U] || state->clock_conflict_reported) return;
    state->clock_conflict_reported = true;
    impl_->diagnostics_.push({.code = "EAWR-SHADER-ROUTE-0007",
        .message = "a second scene owner set a different effect clock than the one that owns it; the first writer's clock is kept",
        .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
}
bool GodotRenderer::Impl::batch_translated_asset(const sim::AssetId asset) const {
    return translation_ && translation_->surfaces.contains(asset);
}
bool GodotRenderer::Impl::translated_colorizes(const sim::AssetId asset) const {
    if (!translation_) return false;
    const auto found = translation_->surfaces.find(asset);
    return found != translation_->surfaces.end() && found->second.surface->program->colorization.has_value();
}
bool GodotRenderer::translated_colorizes(const sim::AssetId asset) const { return impl_->translated_colorizes(asset); }
bool GodotRenderer::translated_asset(const sim::AssetId asset) const {
    return impl_->batch_translated_asset(asset);
}
void GodotRenderer::Impl::set_translation_camera(const FixedCamera& camera) { translation_->camera = camera; }
void GodotRenderer::Impl::retire_translation(const sim::AssetId asset) {
    if (translation_->surfaces.erase(asset)) batch_mark_asset(asset);
}
core::Result<std::unique_ptr<route::Surface>> GodotRenderer::Impl::prepare_translation(
    const assets::Submesh& surface, std::vector<GodotRenderer::BindingTexture>& resolved,
    std::span<const MaterialBinding> overrides) {
    using Result = core::Result<std::unique_ptr<route::Surface>>;
    const auto identity = route::effect_identity(surface.shader);
    if (!identity) return Result::failure(identity.error());
    if (!shader_material::find(*translation_->generation, identity.value())) return Result::success({});
    Current initial; current(initial, translation_->camera, view_transform_, Transform3D(), translation_->sun_toward);
    initial.add_shared(Engine::time, translation_->clock); initial.add_shared(Engine::fog, translation_->fog); add_light_scale(initial, {1.0F, 1.0F, 1.0F});
    add_lighting(initial, *translation_);
    return route::bind(translation_->generation, surface.shader, surface.parameters, initial.values(),
        [&](std::string_view declared) -> std::optional<std::string> {
            auto loaded = translation_->textures ? translation_->textures(declared) : std::nullopt;
            if (!loaded) return {};
            const auto texture_identity = loaded->first;
            resolved.push_back({{}, std::move(loaded->second)}); return texture_identity;
        }, {}, overrides, [&](const shader_material::Program& program) -> std::optional<core::Diagnostic> {
            // Texture lookups of a refused higher variant must not stay in the next variant's binding list.
            resolved.clear();
            const auto refusal = route::provider_refusal(program, bool(fog_), !surface.skin_bones.empty());
            const auto named = [](const char* code, const char* message) {
                return core::Diagnostic{.code = code, .message = message, .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
            };
            if (refusal == route::ProviderRefusal::fog_variant)
                return named("EAWR-SHADER-ROUTE-0003", "current fog route has no admitted native material variant");
            if (refusal == route::ProviderRefusal::vertex_attributes)
                return named("EAWR-SHADER-ROUTE-0005", "authored vertex vectors, colour or secondary UV payload is not qualified for native materials");
            if (refusal == route::ProviderRefusal::skinning)
                return named("EAWR-SHADER-ROUTE-0006", "source palette skinning and its vertex arithmetic order are not qualified for native materials");
            if (refusal == route::ProviderRefusal::colorization)
                return named("EAWR-SHADER-ROUTE-0004", "the Colorization parameter is not a float3 or float4 colour the per-entity team colour can fill");
            return {};
        });
}
core::Result<bool> GodotRenderer::upload_shader_material(const sim::AssetId asset, const assets::Model& model) {
    if (!impl_->translation_ || assets::geometry_stripped(model)) return core::Result<bool>::success(false);
    // Every sampled native image is carried by a named binding. This unused
    // base slot cannot replace an absent authored or engine texture.
    assets::Texture unused;
    unused.width = 1U; unused.height = 1U;
    unused.mips.push_back({1U, 1U, 4U, std::vector<std::byte>(4U, std::byte{255U})});
    return impl_->upload_translation(asset, model, unused, {});
}
core::Result<bool> GodotRenderer::Impl::upload_translation(const sim::AssetId asset, const ModelView& model,
    const assets::Texture& texture, ModelUpload retained_model, const MaterialDescription* overrides) {
    using Result = core::Result<bool>;
    if (!translation_) return Result::success(false);
    const assets::Submesh* selected{};
    std::size_t surfaces{};
    for (const auto& mesh : model.meshes) if (mesh.visible) for (const auto& surface : mesh.submeshes) {
        selected = &surface; ++surfaces;
    }
    if (surfaces == 1U) {
        std::vector<GodotRenderer::BindingTexture> resolved;
        auto prepared = prepare_translation(*selected, resolved,
            overrides ? std::span<const MaterialBinding>{overrides->bindings} : std::span<const MaterialBinding>{});
        if (prepared && prepared.value()) {
            auto surface = std::move(prepared).value();
            for (std::size_t i = 0U; i < resolved.size(); ++i) resolved[i].binding = surface->textures[i].uniform;
            const auto prior = translation_->surfaces.find(asset);
            if (prior != translation_->surfaces.end()) {
                if (!same_surface(*surface, *prior->second.surface))
                    return Result::failure({.code = std::string(diagnostic_codes::duplicate_asset),
                        .message = "translated surface parameters changed under a live asset ID", .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                // View/projection inputs can change between repeated uploads.
                // Compare geometry and decoded images against the original
                // upload while checking authored overrides separately above.
                const auto existing = resources_.find(asset);
                if (existing == resources_.end())
                    return Result::failure({.code = std::string(diagnostic_codes::duplicate_asset),
                        .message = "translated asset retention has no renderer resource", .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                auto retained = upload_resource(asset, model, texture, existing->second.description, resolved, std::move(retained_model));
                return retained ? Result::success(true) : Result::failure(retained.error());
            }
            auto uploaded = upload_resource(asset, model, texture, surface->instance.material, resolved, retained_model);
            if (uploaded) {
                TranslationState::Prepared retained;
                for (const auto& binding : surface->instance.material.bindings) retained.material_names.emplace_back(binding.name.c_str());
                for (const auto& binding : surface->instance.parameters) retained.instance_names.emplace_back(binding.name.c_str());
                retained.surface = std::move(surface);
                translation_->surfaces[asset] = std::move(retained); ++translation_->work.uploaded;
                batch_mark_asset(asset);
                return Result::success(true);
            }
            diagnostics_.push(uploaded.error());
        } else if (!prepared) diagnostics_.push(prepared.error());
    }
    return Result::success(false);
}
core::Result<void> GodotRenderer::Impl::upload(const sim::AssetId asset, const ModelView& model,
    const assets::Texture& texture, const MaterialDescription& description,
    std::span<const GodotRenderer::BindingTexture> binding_textures, ModelUpload retained_model,
    const std::shared_ptr<const assets::Texture>& cached) {
    if (!translation_) return upload_resource(asset, model, texture, description, binding_textures, std::move(retained_model), cached);
    auto native = upload_translation(asset, model, texture, retained_model, &description);
    if (!native) return core::Result<void>::failure(native.error());
    if (native.value()) return core::Result<void>::success();
    // The caller's existing adapter is the only possible fallback. An empty
    // unknown-effect description fails ordinary validation; no generic shader
    // is selected here, and no compiler/cache is reachable from this module.
    auto fallback = upload_resource(asset, model, texture, description, binding_textures, std::move(retained_model), cached);
    if (!fallback) ++translation_->work.refused;
    else if (description.program == "eawr_missing_effect") ++translation_->work.missing_green;
    else ++translation_->work.approximated;
    return fallback;
}
void GodotRenderer::Impl::update_translation(RenderingServer& rendering, const sim::EntityId entity,
    Instance& instance, Resource& resource) {
    const auto found = translation_->surfaces.find(instance.asset_id);
    if (found == translation_->surfaces.end()) return;
    auto& surface = *found->second.surface;
    Current inputs; current(inputs, translation_->camera, view_transform_, instance.object_transform, translation_->sun_toward);
    inputs.add_shared(Engine::time, translation_->clock);
    inputs.add_shared(Engine::fog, translation_->fog);
    add_lighting(inputs, *translation_);
    const auto light = light_scales_.find(entity);
    add_light_scale(inputs, light == light_scales_.end() ? std::array{1.0F, 1.0F, 1.0F} : light->second);
    const bool previously_valid = surface.instance.valid;
    // The same per-entity colour the hand adapters read (set_unit_colorization, stored 0..1): a colorizing program
    // takes it as its Colorization parameter; an entity without one keeps the authored value or the effect default.
    std::optional<std::array<float, 3U>> team_colour;
    if (const auto colour = colorizations_.find(entity); colour != colorizations_.end()) team_colour = colour->second;
    if (auto updated = surface.update(inputs.values(), team_colour); !updated) {
        if (previously_valid) diagnostics_.push(updated.error());
        rendering.instance_set_visible(instance.rid, false);
        instance.applied_visible = false; return;
    }
    for (std::size_t index = 0U; index < surface.instance.material.bindings.size(); ++index) {
        const auto& binding = surface.instance.material.bindings[index];
        if (!std::holds_alternative<std::string>(binding.value)) rendering.material_set_param(resource.material,
            found->second.material_names[index], numeric_value(binding.value));
    }
    for (std::size_t index = 0U; index < surface.instance.parameters.size(); ++index)
        rendering.instance_geometry_set_shader_parameter(instance.rid, found->second.instance_names[index],
            numeric_value(surface.instance.parameters[index].value));
    apply_visibility(rendering, instance, instance.visible);
}
} // namespace eawr::presentation::godot_backend
