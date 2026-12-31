#include "eawr/core/load_profile.hpp"
#include "renderer_upload_internal.hpp"
#include "eawr/presentation/translated_camera.hpp"
#include "depth_band_source.hpp"
#include "floating_depth.hpp" // include-guard: keep (holds_floating_depth)
#include "shader_parameter_list.hpp"
#include "legacy/battle_filters.hpp"
#include "renderer_prewarm_arrays.hpp"
#include "eawr/presentation/shader_activation.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace eawr::presentation::godot_backend {
namespace {
// The private surfaces of one trial drawing.
struct Temporary final {
    RenderingServer& rendering;
    std::array<RID, 10U> rids{};
    ~Temporary() {
        // Instances/viewport release their references before the meshes,
        // skeleton, camera/scenario, material and texture they depend on.
        for (const auto index : std::array<std::size_t, 10U>{6U, 8U, 5U, 2U, 7U, 9U, 4U, 3U, 1U, 0U})
            if (rids[index].is_valid()) rendering.free_rid(rids[index]);
    }
};
struct ProgramPin final : shader_activation::Artifact {
    std::shared_ptr<const CachedShader> shader;
    std::shared_ptr<std::unique_ptr<Temporary>> trial; // empty once it was drawn; the shader outlives it
};
[[nodiscard]] core::Diagnostic prewarm_refusal(std::string reason) {
    return {.code = std::string(diagnostic_codes::shader_compile_failed), .message = "translated material prewarm: " + std::move(reason),
        .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt};
}
[[nodiscard]] Variant legacy_uniform_value(const legacy::UniformValue& value) {
    return std::visit([](const auto& item) -> Variant {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, float>) {
            return item;
        } else if constexpr (std::is_same_v<T, std::array<float, 2>>) {
            return Vector2(item[0], item[1]);
        } else if constexpr (std::is_same_v<T, std::array<float, 3>>) {
            return Vector3(item[0], item[1], item[2]);
        } else {
            return Vector4(item[0], item[1], item[2], item[3]);
        }
    }, value);
}

} // namespace

Array prewarm_mesh_arrays(const bool skinned) {
    Array arrays; arrays.resize(RenderingServer::ARRAY_MAX);
    PackedVector3Array positions, normals;
    PackedVector2Array uv;
    PackedColorArray colors;
    PackedFloat32Array tangents;
    positions.push_back(Vector3(-0.5F, -0.5F, -1.0F)); positions.push_back(Vector3(0.0F, 0.5F, -1.0F));
    positions.push_back(Vector3(0.5F, -0.5F, -1.0F));
    for (int i = 0; i < 3; ++i) {
        normals.push_back(Vector3(0.0F, 0.0F, 1.0F)); uv.push_back(Vector2()); colors.push_back(Color(1, 1, 1, 1));
        tangents.push_back(1.0F); tangents.push_back(0.0F); tangents.push_back(0.0F); tangents.push_back(1.0F);
    }
    arrays[RenderingServer::ARRAY_VERTEX] = positions; arrays[RenderingServer::ARRAY_NORMAL] = normals;
    arrays[RenderingServer::ARRAY_TANGENT] = tangents; arrays[RenderingServer::ARRAY_COLOR] = colors;
    arrays[RenderingServer::ARRAY_TEX_UV] = uv; arrays[RenderingServer::ARRAY_TEX_UV2] = uv;
    const std::array<float, 9U> coefficients{0, 0, 1, 0, 0, 1, 0, 0, 1};
    PackedFloat32Array binormals; binormals.resize(static_cast<int64_t>(coefficients.size()));
    std::memcpy(binormals.ptrw(), coefficients.data(), sizeof(coefficients));
    arrays[RenderingServer::ARRAY_CUSTOM0] = binormals;
    if (skinned) {
        PackedInt32Array bones; PackedFloat32Array weights;
        for (unsigned i = 0U; i < 12U; ++i) { bones.push_back(0); weights.push_back(i % 4U == 0U ? 1.0F : 0.0F); }
        arrays[RenderingServer::ARRAY_BONES] = bones; arrays[RenderingServer::ARRAY_WEIGHTS] = weights;
    }
    return arrays;
}

BitField<RenderingServer::ArrayFormat> prewarm_mesh_format() {
    return BitField<RenderingServer::ArrayFormat>(static_cast<int64_t>(RenderingServer::ARRAY_CUSTOM_RGB_FLOAT)
        << RenderingServer::ARRAY_FORMAT_CUSTOM0_SHIFT);
}

core::Result<std::shared_ptr<const shader_activation::Artifact>> GodotRenderer::begin_shader_prewarm(
    const MaterialDescription& material) {
    using Result = core::Result<std::shared_ptr<const shader_activation::Artifact>>;
    const auto refuse = [](std::string reason) { return Result::failure(prewarm_refusal(std::move(reason))); };
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !impl_) return refuse("renderer unavailable");
    if (material.route != MaterialRoute::modern_spatial) return refuse("material route is not modern spatial");
    if (auto valid = validate_material(material); !valid) return Result::failure(valid.error());
    if (!impl_->shader_cache_) impl_->shader_cache_ = std::make_shared<GodotShaderCache>();
    Impl::Resource resource;
    auto trial = std::unique_ptr<Temporary>(new Temporary{*rendering, {}});
    auto& temporary = *trial;
    // This is an offscreen compiler exercise texture only. It is never
    // retained as an effect resource or substituted into a visible material.
    assets::Texture texture;
    texture.width = texture.height = 1U;
    texture.mips.push_back({1U, 1U, 4U, std::vector<std::byte>(4U, std::byte{255U})});
    resource.texture = Impl::create_texture(*rendering, texture);
    temporary.rids[0U] = resource.texture;
    if (!resource.texture.is_valid()) return refuse("offscreen texture allocation failed");
    Impl::MaterialRefusal refusal;
    const auto uploaded = impl_->upload_material(*rendering, material, resource, refusal);
    temporary.rids[1U] = resource.material;
    // CachedShader owns its shader; an uncached failure is ours to free.
    if (!resource.shared_shader && resource.shader.is_valid()) {
        forget_shader_parameter_list(resource.shader);
        rendering->free_rid(resource.shader);
        resource.shader = RID();
    }
    if (uploaded == Impl::MaterialUpload::shader_compile_failed) return refuse("shader compile probe failed");
    if (uploaded == Impl::MaterialUpload::refused) return refuse("material admission refused: " + refusal.reason);
    if (uploaded != Impl::MaterialUpload::success) return refuse("material upload allocation failed");
    if (!resource.shared_shader) return refuse("shader cache could not retain the admitted program");
    const auto mesh = rendering->mesh_create(); temporary.rids[2U] = mesh;
    const auto scenario = rendering->scenario_create(); temporary.rids[3U] = scenario;
    const auto camera = rendering->camera_create(); temporary.rids[4U] = camera;
    const auto viewport = rendering->viewport_create(); temporary.rids[5U] = viewport;
    const auto instance = rendering->instance_create(); temporary.rids[6U] = instance;
    const auto skinned_mesh = rendering->mesh_create(); temporary.rids[7U] = skinned_mesh;
    const auto skinned_instance = rendering->instance_create(); temporary.rids[8U] = skinned_instance;
    const auto skeleton = rendering->skeleton_create(); temporary.rids[9U] = skeleton;
    if (!mesh.is_valid() || !scenario.is_valid() || !camera.is_valid() || !viewport.is_valid() || !instance.is_valid()
        || !skinned_mesh.is_valid() || !skinned_instance.is_valid() || !skeleton.is_valid())
        return refuse("offscreen mesh/scenario/camera/viewport/instance/skeleton allocation failed");
    const auto format = prewarm_mesh_format();
    const auto arrays = prewarm_mesh_arrays(false);
    rendering->mesh_add_surface_from_arrays(mesh, RenderingServer::PRIMITIVE_TRIANGLES, arrays, {}, {}, format);
    // Exercise the distinct ordinary pre-skinned vertex layout as well.
    const auto skinned_arrays = prewarm_mesh_arrays(true);
    rendering->mesh_add_surface_from_arrays(skinned_mesh, RenderingServer::PRIMITIVE_TRIANGLES, skinned_arrays, {}, {}, format);
    if (rendering->mesh_get_surface_count(mesh) != 1 || rendering->mesh_get_surface_count(skinned_mesh) != 1)
        return refuse("offscreen rigid/skinned vertex layout upload failed");
    rendering->mesh_surface_set_material(mesh, 0, resource.material);
    rendering->mesh_surface_set_material(skinned_mesh, 0, resource.material);
    rendering->instance_set_base(instance, mesh); rendering->instance_set_scenario(instance, scenario);
    rendering->skeleton_allocate_data(skeleton, 1, false);
    rendering->skeleton_bone_set_transform(skeleton, 0, Transform3D());
    rendering->instance_set_base(skinned_instance, skinned_mesh); rendering->instance_set_scenario(skinned_instance, scenario);
    rendering->instance_attach_skeleton(skinned_instance, skeleton);
    rendering->camera_set_orthogonal(camera, 2.0F, 0.01F, 10.0F);
    rendering->viewport_set_size(viewport, 16, 16); rendering->viewport_set_scenario(viewport, scenario);
    // The engine starts the pipelines of every new surface with the next 3D picture, also when the surface is not in it. A draw
    // call would wait for them, so the first picture of this viewport stays empty (SAC-42). When a trial is finished in the same frame, its picture
    // starts the pipelines of all begun ones.
    rendering->instance_set_visible(instance, false); rendering->instance_set_visible(skinned_instance, false);
    rendering->viewport_attach_camera(viewport, camera); rendering->viewport_set_update_mode(viewport, RenderingServer::VIEWPORT_UPDATE_ONCE);
    rendering->viewport_set_active(viewport, true);
    auto pin = std::make_shared<ProgramPin>(); pin->shader = std::move(resource.shared_shader);
    pin->trial = std::make_shared<std::unique_ptr<Temporary>>(std::move(trial));
    return Result::success(std::move(pin));
}

core::Result<void> GodotRenderer::finish_shader_prewarm(const shader_activation::Artifact& begun) {
    const auto refuse = [](std::string reason) { return core::Result<void>::failure(prewarm_refusal(std::move(reason))); };
    auto* rendering = RenderingServer::get_singleton();
    const auto* pin = dynamic_cast<const ProgramPin*>(&begun);
    if (!rendering || !pin || !pin->trial || !*pin->trial) return refuse("no trial drawing was begun");
    const auto trial = std::move(*pin->trial); // released at the end, whatever the answer is
    const auto viewport = trial->rids[5U];
    rendering->instance_set_visible(trial->rids[6U], true); rendering->instance_set_visible(trial->rids[8U], true);
    rendering->viewport_set_update_mode(viewport, RenderingServer::VIEWPORT_UPDATE_ALWAYS);
    bool drawn{};
    int64_t draw_calls{};
    for (unsigned attempt = 0U; attempt < 2U && !drawn; ++attempt) {
        rendering->force_sync(); rendering->force_draw(false, 0.0); rendering->force_sync();
        draw_calls = rendering->viewport_get_render_info(viewport, RenderingServer::VIEWPORT_RENDER_INFO_TYPE_VISIBLE,
            RenderingServer::VIEWPORT_RENDER_INFO_DRAW_CALLS_IN_FRAME);
        drawn = draw_calls >= 2;
    }
    rendering->viewport_set_active(viewport, false);
    if (!drawn) return refuse("offscreen rigid/skinned draw coverage incomplete; draw_calls=" + std::to_string(draw_calls));
    return core::Result<void>::success();
}

core::Result<void> GodotRenderer::set_translated_parameters(const sim::EntityId entity,
    const std::span<const MaterialBinding> parameters) {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !impl_) return core::Result<void>::failure({.code = std::string(diagnostic_codes::backend_unavailable),
        .message = "translated instance backend is unavailable", .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    const auto found = impl_->instances_.find(entity);
    if (found == impl_->instances_.end() || parameters.size() > 16U)
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::invalid_material),
            .message = "translated instance or parameter budget is invalid", .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    for (const auto& parameter : parameters) if (std::holds_alternative<std::string>(parameter.value))
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::invalid_material),
            .message = "translated instance parameters must be numeric", .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    if (!parameters.empty()) {
        found->second.translated_values.reset();
        found->second.translated_parameters = true;
        impl_->batch_mark(entity);
    }
    for (const auto& parameter : parameters) {
        Variant value;
        std::visit([&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, float>) value = item;
            else if constexpr (std::is_same_v<T, assets::Vec3f>) value = Vector3(item.x, item.y, item.z);
            else if constexpr (std::is_same_v<T, assets::Vec4f>) value = Vector4(item.x, item.y, item.z, item.w);
        }, parameter.value);
        rendering->instance_geometry_set_shader_parameter(found->second.rid, StringName(parameter.name.c_str()), value);
    }
    return core::Result<void>::success();
}

// Derives the shadow-receiving variant of a legacy adapter (P1-04). The
// adapters are unshaded because they evaluate their own irradiance; receiving
// a Godot directional shadow needs the lit pipeline, so `unshaded` is replaced
// by `ambient_light_disabled` and a light() function contributes exactly
// mix(shadow_floor, 1, ATTENUATION) per channel, making the lit result the
// unshaded result times the shadow term. An adapter without the expected
// render mode is reported rather than guessed at.
[[nodiscard]] std::optional<std::string> shadow_receiving_variant(const std::string_view source) {
    constexpr std::string_view unshaded = "render_mode unshaded,";
    const std::size_t position = source.find(unshaded);
    if (position == std::string_view::npos) return std::nullopt;
    std::string result(source);
    result.replace(position, unshaded.size(), "render_mode ambient_light_disabled,");
    result += "\nuniform vec3 eawr_shadow_floor = vec3(0.5);\n"
              "void light() {\n"
              "    DIFFUSE_LIGHT += mix(eawr_shadow_floor, vec3(1.0), ATTENUATION);\n"
              "}\n";
    return result;
}

// RenderingServer's reflected parameter list becomes empty when Godot's
// shading-language compiler rejects the source, so a uniform the source is
// known to declare reflects only after that compiler accepted it; neither
// engine stderr nor RID validity is consulted. The backend's per-variant
// GLSL compile by the driver happens later and is not observed here.
[[nodiscard]] bool GodotRenderer::Impl::shader_compiled(
    RenderingServer& rendering, const RID& shader, const StringName& declared) {
    core::load_profile::Scope scope(core::load_profile::Phase::shader_reflection);
    const TypedArray<Dictionary> parameters = shader_parameter_list(rendering, shader);
    for (int64_t index = 0; index < parameters.size(); ++index) {
        const Dictionary parameter = parameters[index];
        if (static_cast<StringName>(parameter.get("name", StringName())) == declared) return true;
    }
    return false;
}

// Modern sources declare nothing the renderer knows, so it injects an
// otherwise-unused eawr_compile_probe directly after the leading
// `shader_type spatial;`. Anchoring it there (not at the first `;`, which
// may sit in a comment or another shader type's declaration) means an
// observed probe also shows that compiler accepted the source as spatial.
[[nodiscard]] std::optional<std::string> GodotRenderer::Impl::with_compile_probe(std::string source) {
    const auto declaration_end = spatial_declaration_end(source);
    if (!declaration_end) return std::nullopt;
    source.insert(*declaration_end, "\nuniform float eawr_compile_probe;\n");
    return source;
}

// Legacy selectors reaching upload passed validate_material, so they name
// an adapter row; modern shader text never enters the message.
[[nodiscard]] std::string GodotRenderer::Impl::compile_failure_message(
    const MaterialDescription& source, const bool shadow_receiving, const sim::AssetId asset_id) {
    if (source.route == MaterialRoute::modern_spatial) {
        return "Godot rejected modern spatial shader compilation for asset "
            + std::to_string(asset_id);
    }
    return "Godot rejected the " + source.program + " " + source.technique + "/"
        + source.pass_name + (shadow_receiving ? " shadow-receiving" : "")
        + " adapter shader compilation for asset " + std::to_string(asset_id);
}

// The selector a refusal names; legacy selectors reaching upload passed
// validate_material, so they are known, bounded family names.
[[nodiscard]] std::string GodotRenderer::Impl::material_label(const MaterialDescription& source, const bool shadow_receiving) {
    if (source.route == MaterialRoute::modern_spatial) return "modern spatial";
    return source.program + " " + source.technique + "/" + source.pass_name
        + (shadow_receiving ? " shadow-receiving" : "");
}

[[nodiscard]] std::optional<std::string_view> GodotRenderer::Impl::legacy_shader_source(
    const MaterialDescription& source) {
    if (legacy::find_family(source) != nullptr) return legacy::shader_source(source);
    if (source.program == "MeshGloss.fx"
        && source.technique == "sph_t0" && source.pass_name == "sph_t0_p0") {
        return source.pass == RenderPass::transparent
            ? meshgloss_shader_alpha : meshgloss_shader_opaque;
    }
    // Fixed-function MESH/BATCHMESH passes (P1-11). The transparent-phase
    // effects are accepted only in the transparent pass and the opaque one
    // only in the opaque pass, so a caller cannot move either across.
    if ((source.program == "MeshAlpha.fx" || source.program == "MeshAlphaGloss.fx"
            || source.program == "BatchMeshAlpha.fx")
        && source.technique == "sph_t1" && source.pass_name == "sph_t1_p0") {
        return source.pass == RenderPass::transparent
            ? std::optional<std::string_view>{fixed_mesh_shader_alpha} : std::nullopt;
    }
    if (source.pass != RenderPass::opaque) return std::nullopt;
    if (source.program == "BatchMeshGloss.fx"
        && source.technique == "sph_t1" && source.pass_name == "sph_t1_p0") {
        return fixed_mesh_shader_opaque;
    }
    const bool rskin =
        (source.program == "RSkinBumpColorize.fx"
            && source.technique == "sph_t0" && source.pass_name == "sph_t0_p0")
        || (source.program == "RSkinGloss.fx"
            && source.technique == "sph_t1" && source.pass_name == "sph_t1_p0")
        || (source.program == "MeshBumpColorize.fx"
            && source.technique == "t0" && source.pass_name == "t0_p0");
    return rskin ? std::optional<std::string_view>{rskin_shader_opaque} : std::nullopt;
}

[[nodiscard]] std::optional<std::string> GodotRenderer::Impl::clouded_legacy_source(const MaterialDescription& source) const {
    if (!cloud_readers_.reads(source.program)) return std::nullopt;
    const legacy::Family* family = legacy::find_family(source);
    const auto selected = legacy_shader_source(source);
    if (family == nullptr || !selected) return std::nullopt;
    return cloud_layer_source::clouded(*selected, family->cloud_terms);
}

// The engine takes a depth buffer of 32-bit floating point numbers when the card has one, and 24-bit whole numbers otherwise. Those
// cannot hold the bands of MaterialDescription::depth_scale, so there every surface keeps its real depth.
bool holds_floating_depth(RenderingServer& rendering) {
    static const bool supported = [&] {
        const auto* device = rendering.get_rendering_device();
        BitField<RenderingDevice::TextureUsageBits> usage(RenderingDevice::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        usage.set_flag(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
        return device && device->texture_is_format_supported_for_usage(RenderingDevice::DATA_FORMAT_D32_SFLOAT_S8_UINT, usage);
    }();
    return supported;
}

[[nodiscard]] GodotRenderer::Impl::MaterialUpload GodotRenderer::Impl::upload_material(
    RenderingServer& rendering,
    const MaterialDescription& source,
    Resource& target,
    MaterialRefusal& refusal) {
    core::load_profile::Scope load_scope(core::load_profile::Phase::material);
    // Register before the first translated prewarm. Runtime enumeration of the
    // global parameters is editor-only, so keep the registration process-wide.
    if (source.shared_program) {
        [[maybe_unused]] static const bool registered = [&rendering] {
            for (const char* name : shader_material::camera_columns)
                rendering.global_shader_parameter_add(StringName(name), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
            return true;
        }();
    }
    std::string_view shader_source;
    std::optional<std::string> modern_source;
    std::string clouded_source;
    std::string receiving_source;
    // Legacy adapters all declare BaseTexture; modern sources carry the
    // injected probe. Either must reflect before the material is built.
    StringName declared("BaseTexture");
    if (source.route == MaterialRoute::legacy_effect) {
        const auto selected = legacy_shader_source(source);
        // validate_material() is the public fail-closed gate, but keep the
        // upload selection independently exhaustive: a future selector
        // cannot silently inherit MeshGloss or the RSKIN adapter.
        if (!selected) return MaterialUpload::failed;
        shader_source = *selected;
        // The map's cloud layer comes first: the shadow variant, the fog of war and the distance fog act on the darkened colour.
        if (auto clouded = clouded_legacy_source(source)) {
            clouded_source = std::move(*clouded);
            shader_source = clouded_source;
            target.clouded = true;
        }
        if (lighting_ && lighting_->shadows && legacy::receives_shadows(source)) {
            if (auto variant = shadow_receiving_variant(shader_source)) {
                receiving_source = std::move(*variant);
                shader_source = receiving_source;
                target.shadow_receiving = true;
            } else {
                target.shadow_variant_failed = true;
            }
        }
    } else if (source.shared_program && shader_cache_
        && (target.shared_shader = shader_cache_->impl_->translations.find(source, stored_output::active(), shader_source))) {
        target.shader = target.shared_shader->shader;
        declared = StringName("eawr_compile_probe");
    } else {
        modern_source = with_compile_probe(source.program_text().empty()
            ? std::string(modern_shader_smoke) : source.program_text());
        if (!modern_source) return MaterialUpload::shader_compile_failed;
        shader_source = *modern_source;
        declared = StringName("eawr_compile_probe");
    }
    // The environment's distance fog for the adapters whose retail vertex stage fogs (distance_fog_source.hpp). Every other
    // source, and every fogged one while the fog is off, is unchanged in its output.
    std::string fogged_source;
    if (source.route == MaterialRoute::legacy_effect) {
        if (auto fogged = distance_fogged(shader_source, source.program)) {
            fogged_source = std::move(*fogged);
            shader_source = fogged_source;
        }
    }
    std::string background_source;
    if (source.depth_scale != 1.0F && holds_floating_depth(rendering)) {
        auto banded = depth_band_source::banded(shader_source, source.depth_scale);
        if (!banded) return MaterialUpload::shader_compile_failed;
        background_source = std::move(*banded);
        shader_source = background_source;
    }
    target.cutout = detail::cuts_holes(shader_source);
    std::string uploaded = target.shared_shader ? std::string{} : stored_output::backend_source(shader_source);
    if (source.route == MaterialRoute::legacy_effect)
        target.battle_filtered = legacy::apply_battle_filters(uploaded, target.filter_program, battle_filters_);
    if (shader_cache_ && !target.shared_shader) {
        target.shared_shader = shader_cache_->impl_->find(uploaded);
        if (target.shared_shader) target.shader = target.shared_shader->shader;
    }
    std::vector<std::string> new_tokens;
    std::vector<ReflectedUniform> new_uniforms;
    if (!target.shared_shader) {
        {
            core::load_profile::Scope scope(core::load_profile::Phase::shader_compile);
            target.shader = rendering.shader_create();
            rendering.shader_set_code(target.shader, String::utf8(
                uploaded.data(), static_cast<int64_t>(uploaded.size())));
        }
        if (!shader_compiled(rendering, target.shader, declared)) {
            return MaterialUpload::shader_compile_failed;
        }
        {
            core::load_profile::Scope scope(core::load_profile::Phase::shader_reflection);
            new_tokens = shader_tokens(uploaded).value_or(std::vector<std::string>{});
            new_uniforms = reflected_uniforms(rendering, target.shader);
        }
        if (auto problem = portable_limit_problem(new_uniforms, new_tokens)) {
            refusal = {diagnostic_codes::shader_compile_failed, "shader", std::move(*problem)};
            return MaterialUpload::refused;
        }
        // SH-42 #13184: record the engine-supplied decision now, while the tokens are in hand, so the cached shader
        // need not keep them for the later binding check.
        annotate_engine_supplied(new_uniforms, new_tokens);
    }
    // The exact immutable source already passed compiler/portable admission
    // on a hit. Its required probe must still match this upload's route.
    const auto& uniforms = target.shared_shader ? target.shared_shader->uniforms : new_uniforms;
    const std::string required = utf8(String(declared));
    if (!std::any_of(uniforms.begin(), uniforms.end(), [&](const ReflectedUniform& uniform) {
            return uniform.name == required;
        })) {
        return MaterialUpload::shader_compile_failed;
    }
    // Bindings belong to this material, so admission runs on every upload,
    // including hits; no material RID exists yet. Invalid sources/refusals
    // never enter the cache.
    if (auto problem = binding_problem(source, uniforms)) {
        refusal = {diagnostic_codes::invalid_material, "material", std::move(*problem)};
        return MaterialUpload::refused;
    }
    if (shader_cache_ && !target.shared_shader) {
        auto accepted = std::make_shared<CachedShader>();
        accepted->shader = target.shader;
        accepted->uniforms = std::move(new_uniforms);
        if (auto admitted = shader_cache_->impl_->admit(uploaded, accepted)) {
            target.shared_shader = std::move(admitted);
            if (source.shared_program)
                shader_cache_->impl_->translations.remember(source, stored_output::active(), target.shared_shader);
        }
        else accepted->shader = RID(); // Refused: the resource keeps owning its RID, the temporary must not free it.
    }
    target.material = rendering.material_create();
    rendering.material_set_shader(target.material, target.shader);
    configure_material(rendering, source, target.material, target.texture, target.binding_textures);
    return target.shader.is_valid() && target.material.is_valid()
        ? MaterialUpload::success : MaterialUpload::failed;
}

// Everything a material needs besides its shader. The opt-in fog variant
// is configured by this same function, so both carry identical pass
// priority, bindings, legacy constants and lighting.
void GodotRenderer::Impl::configure_material(
    RenderingServer& rendering,
    const MaterialDescription& source,
    const RID& material,
    const RID& texture,
    const std::vector<std::pair<std::string, RID>>& binding_textures) const {
    core::load_profile::Scope scope(core::load_profile::Phase::material_binding);
    rendering.material_set_render_priority(material, render_pass_priority(source.pass));
    for (const MaterialBinding& binding : source.bindings) {
        Variant value;
        std::visit([&](const auto& item) {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, float>) {
                value = item;
            } else if constexpr (std::is_same_v<T, assets::Vec3f>) {
                value = Vector3(item.x, item.y, item.z);
            } else if constexpr (std::is_same_v<T, assets::Vec4f>) {
                value = Vector4(item.x, item.y, item.z, item.w);
            } else if constexpr (std::is_same_v<T, std::string>) {
                const auto shared = shared_name(item)
                    ? shared_textures_.find(shared_key(item)) : shared_textures_.end();
                value = shared != shared_textures_.end() ? shared->second : texture;
                for (const auto& [name, bound] : binding_textures) {
                    if (name == binding.name) value = bound;
                }
            }
        }, binding.value);
        rendering.material_set_param(material, StringName(binding.name.c_str()), value);
    }
    if (source.route == MaterialRoute::legacy_effect) {
        rendering.material_set_param(material, StringName("BaseTexture"), texture);
        if (source.program == "RSkinGloss.fx")
            rendering.material_set_param(material, StringName("eawr_plain_gloss"), true);
        const Vector3 light_direction = Vector3(0.35F, 0.75F, 0.56F).normalized();
        const std::array<float, 3> light{
            static_cast<float>(light_direction.x), static_cast<float>(light_direction.y),
            static_cast<float>(light_direction.z)};
        rendering.material_set_param(material, StringName("eawr_sph_r"),
            godot_matrix(meshgloss_hemisphere_matrix(0.08F, 2.0F, light)));
        rendering.material_set_param(material, StringName("eawr_sph_g"),
            godot_matrix(meshgloss_hemisphere_matrix(0.08F, 1.88F, light)));
        rendering.material_set_param(material, StringName("eawr_sph_b"),
            godot_matrix(meshgloss_hemisphere_matrix(0.10F, 1.72F, light)));
        // Adapters that light the sun per pixel read the fill lights alone
        // (SPH_LIGHT_FILL) and the sun's diffuse colour: under the P0
        // constants the fill is the ambient term and the sun the directional.
        rendering.material_set_param(material, StringName("eawr_sph_fill_r"),
            godot_matrix(meshgloss_hemisphere_matrix(0.08F, 0.0F, light)));
        rendering.material_set_param(material, StringName("eawr_sph_fill_g"),
            godot_matrix(meshgloss_hemisphere_matrix(0.08F, 0.0F, light)));
        rendering.material_set_param(material, StringName("eawr_sph_fill_b"),
            godot_matrix(meshgloss_hemisphere_matrix(0.10F, 0.0F, light)));
        rendering.material_set_param(material, StringName("eawr_light_ambient"), Vector3(0.08F, 0.08F, 0.10F));
        rendering.material_set_param(material, StringName("eawr_light_diffuse"), Vector3(2.0F, 1.88F, 1.72F));
        rendering.material_set_param(material, StringName("eawr_light_direction"), light_direction);
        rendering.material_set_param(material, StringName("eawr_light_specular"),
            Vector3(2.0F, 1.88F, 1.72F));
        rendering.material_set_param(material, StringName("eawr_light_scale"),
            Vector4(1.0F, 1.0F, 1.0F,
                source.pass == RenderPass::transparent && source.program == "MeshGloss.fx"
                    ? 0.5F : 1.0F));
        for (const legacy::Uniform& uniform : legacy::uniforms(source)) {
            rendering.material_set_param(material, StringName(String::utf8(uniform.name.data(),
                static_cast<int64_t>(uniform.name.size()))), legacy_uniform_value(uniform.value));
        }
        apply_unbound_samplers(rendering, material, source);
    }
    // Without a lighting state the P0 constants above stand unchanged.
    apply_lighting_params(rendering, material);
    apply_light_lobe_params(rendering, material, source);
    apply_wind_params(rendering, material, source);
    apply_sky_cube_params(rendering, material, source);
    apply_mirror_params(rendering, material, source);
}

void GodotRenderer::Impl::apply_light_lobe_params(
    RenderingServer& rendering, const RID& material, const MaterialDescription& source) const {
    if (!legacy::reads_light_lobes(source)) return;
    namespace lobes = legacy::mesh_bump_lobes_colorize;
    lobes::LightMatrices all{}, fill{};
    // The P0 constants configure_material binds without a lighting state.
    const Vector3 direction = Vector3(0.35F, 0.75F, 0.56F).normalized();
    std::array<float, 3> toward{
        static_cast<float>(direction.x), static_cast<float>(direction.y), static_cast<float>(direction.z)};
    std::array<float, 3> sun{2.0F, 1.88F, 1.72F};
    if (lighting_) {
        all = lighting_->sph;
        fill = lighting_->sph_fill;
        toward = lighting_->toward_light;
        sun = lighting_->sun_diffuse;
    } else {
        constexpr std::array<float, 3> ambient{0.08F, 0.08F, 0.10F};
        for (std::size_t channel = 0; channel < 3; ++channel) {
            const SphChannelMatrix whole = meshgloss_hemisphere_matrix(ambient[channel], sun[channel], toward);
            const SphChannelMatrix rest = meshgloss_hemisphere_matrix(ambient[channel], 0.0F, toward);
            for (std::size_t cell = 0; cell < 16; ++cell) {
                all[channel][cell] = whole.columns[cell / 4][cell % 4];
                fill[channel][cell] = rest.columns[cell / 4][cell % 4];
            }
        }
    }
    PackedVector4Array terms;
    for (const auto& row : lobes::light_terms(all, fill, toward, sun)) terms.push_back(Vector4(row[0], row[1], row[2], row[3]));
    rendering.material_set_param(material, StringName("eawr_light_terms"), terms);
}

void GodotRenderer::Impl::apply_unbound_samplers(
    RenderingServer& rendering, const RID& material, const MaterialDescription& source) const {
    for (const legacy::TextureBinding& sampled : legacy::binding_textures(source)) {
        if (sampled.unbound == legacy::UnboundSampler::refused || legacy::bindings::count(source, sampled.name) != 0) continue;
        RID& texel = unbound_textures_[static_cast<std::size_t>(sampled.unbound)];
        if (!texel.is_valid()) {
            const auto rgba = legacy::unbound_texel(sampled.unbound);
            Ref<Image> image = Image::create_empty(1, 1, false, Image::FORMAT_RGBA8);
            image->fill(Color(rgba[0] / 255.0F, rgba[1] / 255.0F, rgba[2] / 255.0F, rgba[3] / 255.0F));
            texel = rendering.texture_2d_create(image);
        }
        if (texel.is_valid()) {
            rendering.material_set_param(material, StringName(String::utf8(sampled.name.data(),
                static_cast<int64_t>(sampled.name.size()))), texel);
        }
    }
}

void GodotRenderer::Impl::apply_sky_cube_params(
    RenderingServer& rendering, const RID& material, const MaterialDescription& source) const {
    // The ice and water of a land map read it too; they are no effect family.
    if (!legacy::reads_sky_cube(source) && source.program_text().find("uniform sampler2D eawr_sky_cube ") == std::string::npos) return;
    if (!sky_cube_.is_valid()) {
        // One black texel per face: the reflection term adds nothing until a scene renders its cube.
        Ref<Image> black = Image::create_empty(
            legacy::sky_cube::atlas_columns, legacy::sky_cube::atlas_rows, false, Image::FORMAT_RGBA8);
        black->fill(Color(0.0F, 0.0F, 0.0F, 1.0F));
        sky_cube_ = rendering.texture_2d_create(black);
    }
    if (sky_cube_.is_valid()) rendering.material_set_param(material, StringName("eawr_sky_cube"), sky_cube_);
}

GodotRenderer::SkyCubeCapture GodotRenderer::Impl::capture_sky_cube(
    const std::span<const sim::EntityId> sky_entities, const bool allow_partial) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr || !scenario_.is_valid()) return SkyCubeCapture::failed;
    // A cheap readiness check first: a cube baked from part of the dome would stay for the whole scene, so every given
    // instance must exist unless the caller accepts a partial set after waiting long enough.
    std::vector<RID> instances;
    instances.reserve(sky_entities.size());
    for (const sim::EntityId entity : sky_entities) {
        const auto found = instances_.find(entity);
        if (found != instances_.end() && found->second.rid.is_valid()) instances.push_back(found->second.rid);
    }
    if (instances.empty()) return SkyCubeCapture::not_ready;
    const bool whole = instances.size() == sky_entities.size();
    if (!whole && !allow_partial) return SkyCubeCapture::not_ready;
    // A forced draw costs a frame: after one the driver refused, wait a moment. The caller bounds the time in all.
    const auto started = std::chrono::steady_clock::now();
    if (started < sky_cube_retry_at_) return SkyCubeCapture::not_ready;
    // The capture cameras look all around, so a sky piece waiting out of the scene camera's view is put in place first.
    for (const sim::EntityId entity : sky_entities) {
        const auto found = instances_.find(entity);
        if (found == instances_.end() || found->second.parking.slot == 0) continue;
        parked_.unbound(found->second);
        rendering->instance_set_transform(found->second.rid, world_transform(found->second));
    }
    // The sky instances join a layer of their own; only the capture cameras are limited to it, the scene camera still sees
    // every layer.
    constexpr std::uint32_t sky_layer = 1U << 19U;
    for (const RID& instance : instances) rendering->instance_set_layer_mask(instance, 1U | sky_layer);
    constexpr std::int32_t edge = legacy::sky_cube::face_edge;
    constexpr std::size_t face_count = legacy::sky_cube::faces.size();
    // One viewport and camera per face, all drawn by ONE forced draw (one frame instead of one per face).
    std::array<RID, face_count> viewports{};
    std::array<RID, face_count> cameras{};
    for (std::size_t face = 0; face < face_count; ++face) {
        viewports[face] = rendering->viewport_create();
        cameras[face] = rendering->camera_create();
        rendering->viewport_set_size(viewports[face], edge, edge);
        rendering->viewport_set_scenario(viewports[face], scenario_);
        rendering->viewport_set_transparent_background(viewports[face], false);
        rendering->viewport_set_msaa_3d(viewports[face], RenderingServer::VIEWPORT_MSAA_DISABLED);
        rendering->viewport_set_screen_space_aa(viewports[face], RenderingServer::VIEWPORT_SCREEN_SPACE_AA_DISABLED);
        project_sky_cube_camera(cameras[face]);
        rendering->camera_set_cull_mask(cameras[face], sky_layer);
        const legacy::sky_cube::Face& view = legacy::sky_cube::faces[face];
        const legacy::sky_cube::Vec3 right = legacy::sky_cube::right_of(view);
        Transform3D transform;
        transform.basis = Basis(Vector3(right[0], right[1], right[2]), Vector3(view.up[0], view.up[1], view.up[2]),
            Vector3(-view.forward[0], -view.forward[1], -view.forward[2]));
        rendering->camera_set_transform(cameras[face], transform);
        rendering->viewport_attach_camera(viewports[face], cameras[face]);
        rendering->viewport_set_active(viewports[face], true);
        rendering->viewport_set_update_mode(viewports[face], RenderingServer::VIEWPORT_UPDATE_ONCE);
    }
    rendering->force_draw(false, 0.0);
    Ref<Image> atlas = Image::create_empty(
        legacy::sky_cube::atlas_width, legacy::sky_cube::atlas_height, false, Image::FORMAT_RGBA8);
    bool complete = true;
    std::array<std::array<float, 3>, 6> means{};
    for (std::size_t face = 0; face < face_count && complete; ++face) {
        Ref<Image> drawn = rendering->texture_2d_get(rendering->viewport_get_texture(viewports[face]));
        if (drawn.is_null() || drawn->is_empty() || drawn->get_width() != edge || drawn->get_height() != edge) {
            complete = false;
            break;
        }
        drawn->convert(Image::FORMAT_RGBA8);
        {
            const PackedByteArray pixels = drawn->get_data();
            std::array<double, 3> sum{};
            const int64_t count = pixels.size() / 4;
            for (int64_t pixel = 0; pixel < count; ++pixel) {
                for (std::size_t channel = 0; channel < 3; ++channel) sum[channel] += pixels[pixel * 4 + static_cast<int64_t>(channel)];
            }
            for (std::size_t channel = 0; channel < 3; ++channel) {
                means[face][channel] = count > 0 ? static_cast<float>(sum[channel] / (255.0 * static_cast<double>(count))) : 0.0F;
            }
        }
        const auto texel = legacy::sky_cube::atlas_texel(face, 0, 0);
        atlas->blit_rect(drawn, Rect2i(0, 0, edge, edge), Vector2i(texel[0], texel[1]));
    }
    // A face that could not be decoded is dark, and this one picture stays for the whole battle: take it again later.
    bool decoded = true;
    for (std::size_t face = 0; face < face_count; ++face) {
        if (undecoded_pictures().any()) {
            const auto target = static_cast<std::uint64_t>(rendering->viewport_get_render_target(viewports[face]).get_id());
            if (undecoded_pictures().contains(target)) decoded = false;
            undecoded_pictures().set(target, false);
        }
        rendering->viewport_set_active(viewports[face], false);
        rendering->free_rid(viewports[face]);
        rendering->free_rid(cameras[face]);
    }
    if (!decoded) {
        sky_cube_retry_at_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        return SkyCubeCapture::not_ready;
    }
    if (!complete) return SkyCubeCapture::failed;
    const RID cube = rendering->texture_2d_create(atlas);
    if (!cube.is_valid()) return SkyCubeCapture::failed;
    if (sky_cube_.is_valid()) rendering->free_rid(sky_cube_);
    sky_cube_ = cube;
    sky_cube_image_ = atlas;
    sky_cube_means_ = means;
    for (const auto& [asset, resource] : resources_) {
        if (resource.material.is_valid()) apply_sky_cube_params(*rendering, resource.material, resource.description);
        const auto consumer = fog_consumers_.find(asset);
        if (consumer != fog_consumers_.end() && consumer->second.material.is_valid()) {
            apply_sky_cube_params(*rendering, consumer->second.material, resource.description);
        }
    }
    sky_cube_capture_ms_ = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return whole ? SkyCubeCapture::captured : SkyCubeCapture::captured_partial;
}

// ---- The mirror picture of flat water (LWD-14 to LWD-18, docs/behaviour/land-water-draw.md) ----
//
// The camera stands at the eye mirrored at the water and looks straight up. Its near plane is the water, so nothing below the
// water is drawn and no program has to cut anything off, and the picture is a map of the water surface: the ray from the
// mirrored eye through a place of the surface is the ray that a flat mirror there sends on.

bool GodotRenderer::Impl::set_mirror(GodotRenderer::MirrorPicture mirror) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !attach_scene_ || !scenario_.is_valid() || !camera_.is_valid()) return false;
    free_mirror(*rendering);
    mirror.edge = std::clamp<std::uint32_t>(mirror.edge, 256U, 1024U); // LWD-14
    mirror_ = std::move(mirror);
    constexpr float none = 1.0e9F;
    mirror_area_ = {none, none, -none, -none};
    for (const water_view::Rectangle& piece : mirror_->pieces) {
        mirror_area_ = {std::min(mirror_area_[0], piece[0]), std::min(mirror_area_[1], piece[1]),
            std::max(mirror_area_[2], piece[2]), std::max(mirror_area_[3], piece[3])};
    }
    mirror_camera_ = rendering->camera_create();
    rendering->camera_set_cull_mask(mirror_camera_, GodotRenderer::mirror_layer);
    // An environment of its own instead of the scene's.
    mirror_environment_ = rendering->environment_create();
    rendering->environment_set_background(mirror_environment_, RenderingServer::ENV_BG_COLOR);
    rendering->environment_set_bg_color(mirror_environment_, Color(1.0F, 1.0F, 1.0F)); // LWD-18; not used with empty places
    // The background is no light: without this the engine takes its colour as the ambient light and as what surfaces reflect.
    rendering->environment_set_ambient_light(mirror_environment_, Color(0.0F, 0.0F, 0.0F),
        RenderingServer::ENV_AMBIENT_SOURCE_DISABLED, 0.0, 0.0, RenderingServer::ENV_REFLECTION_SOURCE_DISABLED);
    rendering->environment_set_tonemap(mirror_environment_, RenderingServer::ENV_TONE_MAPPER_LINEAR, 1.0, 1.0);
    rendering->camera_set_environment(mirror_camera_, mirror_environment_);
    if (stored_compositor_.effect.is_valid()) {
        // No bloom in it (LWD-16). The scene's compositor carries the bloom and every camera of the scene takes it; over the white
        // background it would wash out all that is dark. So the mirror's has the decode alone.
        mirror_compositor_ = rendering->compositor_create();
        TypedArray<RID> effects;
        effects.push_back(stored_compositor_.effect);
        rendering->compositor_set_compositor_effects(mirror_compositor_, effects);
        rendering->camera_set_compositor(mirror_camera_, mirror_compositor_);
    }
    mirror_viewport_ = rendering->viewport_create();
    const auto edge = static_cast<std::int32_t>(mirror_->edge);
    rendering->viewport_set_size(mirror_viewport_, edge, edge);
    rendering->viewport_set_scenario(mirror_viewport_, scenario_);
    rendering->viewport_set_transparent_background(mirror_viewport_, mirror_->empty_places);
    rendering->viewport_set_msaa_3d(mirror_viewport_, RenderingServer::VIEWPORT_MSAA_DISABLED);
    rendering->viewport_set_screen_space_aa(mirror_viewport_, RenderingServer::VIEWPORT_SCREEN_SPACE_AA_DISABLED);
    rendering->viewport_attach_camera(mirror_viewport_, mirror_camera_);
    // Drawn before the picture that reads it.
    rendering->viewport_set_parent_viewport(mirror_viewport_, viewport_);
    rendering->viewport_set_update_mode(mirror_viewport_, RenderingServer::VIEWPORT_UPDATE_DISABLED);
    rendering->viewport_set_active(mirror_viewport_, true);
    // Light without shadows (LWD-16) for the mirror camera alone. The scene camera does not see that layer and the mirror camera
    // not the sun's, so the shadow map is drawn once, for the scene.
    mirror_light_ = rendering->directional_light_create();
    rendering->light_set_color(mirror_light_, Color(1.0F, 1.0F, 1.0F));
    rendering->light_set_param(mirror_light_, RenderingServer::LIGHT_PARAM_ENERGY, 1.0);
    rendering->light_set_shadow(mirror_light_, false);
    mirror_light_instance_ = rendering->instance_create2(mirror_light_, scenario_);
    rendering->instance_set_layer_mask(mirror_light_instance_, GodotRenderer::mirror_layer);
    rendering->camera_set_cull_mask(camera_, 0xFFFFFU & ~GodotRenderer::mirror_layer);
    // The next camera and light aim the mirror's, also when they did not change.
    view_cull_.reset();
    if (lighting_) set_lighting(GodotRenderer::LightingState(*lighting_));
    // The engine gives out a name also when the card refuses the picture; only the texture behind the name tells.
    if (rendering->get_rendering_device() == nullptr
        || rendering->texture_get_rd_texture(rendering->viewport_get_texture(mirror_viewport_)).is_valid()) return true;
    free_mirror(*rendering);
    return false;
}

void GodotRenderer::Impl::free_mirror(RenderingServer& rendering) {
    if (!mirror_) return;
    for (RID* rid : {&mirror_viewport_, &mirror_light_instance_, &mirror_light_, &mirror_camera_, &mirror_environment_, &mirror_compositor_}) {
        if (rid->is_valid()) rendering.free_rid(*rid);
        *rid = RID();
    }
    if (camera_.is_valid()) rendering.camera_set_cull_mask(camera_, 0xFFFFFU);
    mirror_.reset();
    mirrored_entities_.clear();
    mirror_drawn_ = false;
}

void GodotRenderer::Impl::orient_mirror_sun(const Transform3D& sun) {
    if (!mirror_) return;
    if (auto* rendering = RenderingServer::get_singleton()) rendering->instance_set_transform(mirror_light_instance_, sun);
}

void GodotRenderer::Impl::set_mirrored(const sim::EntityId entity_id, const bool mirrored) {
    if (!mirror_) return;
    const bool changed = mirrored ? mirrored_entities_.insert(entity_id).second : mirrored_entities_.erase(entity_id) != 0;
    const auto instance = changed ? instances_.find(entity_id) : instances_.end();
    if (instance == instances_.end()) return;
    if (auto* rendering = RenderingServer::get_singleton()) join_mirror(*rendering, entity_id, instance->second);
    batch_mark(entity_id);
}

void GodotRenderer::Impl::join_mirror(RenderingServer& rendering, const sim::EntityId entity_id, Instance& instance) const {
    const bool mirrored = mirrored_entities_.contains(entity_id);
    if (mirrored == instance.mirrored || !instance.rid.is_valid()) return;
    instance.mirrored = mirrored;
    rendering.instance_set_layer_mask(instance.rid, mirrored ? 1U | GodotRenderer::mirror_layer : 1U);
}

// Seen in the mirror is what the scene camera would see at the place mirrored at the water.
bool GodotRenderer::Impl::in_mirror(const std::array<float, 4>& sphere) const {
    return mirror_drawn_ && sphere[1] + sphere[3] > mirror_->height
        && view_cull_->visible({sphere[0], 2.0F * mirror_->height - sphere[1], sphere[2]}, sphere[3], {});
}

void GodotRenderer::Impl::aim_mirror(const FixedCamera& camera, const float aspect) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !mirror_) return;
    const Vector3 eye(camera.eye[0], camera.eye[1], camera.eye[2]);
    const float above = static_cast<float>(eye.y) - mirror_->height;
    // Axes of the picture: right and ahead of the scene camera, level. `across` and `ahead` span the water that it sees.
    const Basis view = view_transform_.basis;
    Vector3 right = view.get_column(0);
    right.y = 0.0F;
    right = right.length_squared() > 0.0001F ? right.normalized() : Vector3(1.0F, 0.0F, 0.0F);
    const Vector3 forward(right.z, 0.0F, -right.x);
    constexpr float none = 1.0e9F;
    std::array<float, 2> across{none, -none}, ahead{none, -none};
    water_view::Area seen;
    if (above > 1.0F) {
        const float tan_y = std::tan(camera.vertical_fov_degrees * 0.5F * 0.017453292519943295F);
        const auto axis = [&view](const int column, const float sign) {
            const Vector3 value = view.get_column(column) * sign;
            return std::array<float, 3>{static_cast<float>(value.x), static_cast<float>(value.y), static_cast<float>(value.z)};
        };
        seen = water_view::seen_area({.eye = {camera.eye[0], camera.eye[1], camera.eye[2]}, .right = axis(0, 1.0F), .up = axis(1, 1.0F),
            .ahead = axis(2, -1.0F), .tan_x = tan_y * aspect, .tan_y = tan_y, .near_plane = camera.near_plane,
            .far_plane = camera.far_plane}, mirror_->height, mirror_area_);
        for (const water_view::Place& corner : seen.around()) {
            const Vector3 reach(corner[0] - eye.x, 0.0F, corner[1] - eye.z);
            const auto a = static_cast<float>(reach.dot(right)), b = static_cast<float>(reach.dot(forward));
            across = {std::min(across[0], a), std::max(across[1], a)};
            ahead = {std::min(ahead[0], b), std::max(ahead[1], b)};
        }
    }
    mirror_drawn_ = water_view::any_seen(seen, mirror_->pieces) && across[1] > across[0] && ahead[1] > ahead[0];
    rendering->viewport_set_update_mode(mirror_viewport_,
        mirror_drawn_ ? RenderingServer::VIEWPORT_UPDATE_ALWAYS : RenderingServer::VIEWPORT_UPDATE_DISABLED);
    if (!mirror_drawn_) return;
    // Square, as the picture is; a little more than seen, for the waves.
    const float side = 1.04F * std::max(across[1] - across[0], ahead[1] - ahead[0]);
    const Vector2 centre((across[0] + across[1]) * 0.5F, (ahead[0] + ahead[1]) * 0.5F);
    Transform3D place;
    // Looks along +Y; right stays right and the top edge of the picture is the near side.
    place.basis = Basis(right, -forward, Vector3(0.0F, -1.0F, 0.0F));
    place.origin = Vector3(eye.x, 2.0F * mirror_->height - eye.y, eye.z);
    rendering->camera_set_transform(mirror_camera_, place);
    rendering->camera_set_frustum(mirror_camera_, side, Vector2(centre.x, -centre.y), above, above + camera.far_plane);
    const auto row = [&](const Vector3& axis, const float middle) {
        const Vector3 scaled = axis / side;
        return Vector3(scaled.x, scaled.z, 0.5F - (static_cast<float>(axis.x * eye.x + axis.z * eye.z) + middle) / side);
    };
    rendering->global_shader_parameter_set(StringName("eawr_mirror_u"), row(right, static_cast<float>(centre.x)));
    rendering->global_shader_parameter_set(StringName("eawr_mirror_v"), row(forward, static_cast<float>(centre.y)));
}

void GodotRenderer::Impl::apply_mirror_params(
    RenderingServer& rendering, const RID& material, const MaterialDescription& source) const {
    if (!mirror_ || source.program_text().find("uniform sampler2D eawr_mirror ") == std::string::npos) return;
    rendering.material_set_param(material, StringName("eawr_mirror"), rendering.viewport_get_texture(mirror_viewport_));
}

} // namespace eawr::presentation::godot_backend
