#include <algorithm>
#include <array>
#include <cmath>
#include "eawr/core/text.hpp"
#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/assets/geometry_stripped.hpp"

#include "renderer_internal.hpp"
#include "renderer_upload_internal.hpp" // engine_supplied_mismatches (SH-42 #13184)
#include "shader_parameter_list.hpp"
#include "lighting_propagation.hpp"
#include "distance_fog_source.hpp"
#include "cloud_layer_source.hpp"
#include <cstring>
#include <godot_cpp/variant/utility_functions.hpp>
#include "texture_budget.hpp"
#include "device_memory_probe.hpp"
#include "particle_culling.hpp"
#include "global_shadow_quality.hpp"

namespace eawr::presentation::godot_backend {

namespace {
detail::GlobalShadowQuality directional_shadow_quality;

void apply_directional_shadow_settings(RenderingServer& rendering, const GodotRenderer::LightingState& lighting) {
    rendering.directional_shadow_atlas_set_size(lighting.shadow_atlas_size, true);
    std::optional<RenderingServer::ShadowQuality> shadow_quality;
    switch (lighting.shadow_filter) {
    case GodotRenderer::ShadowFilter::soft_low:
        shadow_quality = RenderingServer::SHADOW_QUALITY_SOFT_LOW;
        break;
    case GodotRenderer::ShadowFilter::soft_medium:
        shadow_quality = RenderingServer::SHADOW_QUALITY_SOFT_MEDIUM;
        break;
    case GodotRenderer::ShadowFilter::soft_high:
        shadow_quality = RenderingServer::SHADOW_QUALITY_SOFT_HIGH;
        break;
    }
    if (shadow_quality) {
        directional_shadow_quality.apply(static_cast<std::uint64_t>(rendering.get_instance_id()),
            static_cast<int>(*shadow_quality), [&] { rendering.directional_soft_shadow_filter_set_quality(*shadow_quality); });
    }
}
}

[[nodiscard]] std::string utf8(const String& value) {
    const CharString converted = value.utf8();
    return std::string(converted.get_data(), converted.length());
}

[[nodiscard]] Transform3D transform_from(const std::array<float, 16>& matrix) {
    return Transform3D(
        Basis(
            Vector3(matrix[0], matrix[1], matrix[2]),
            Vector3(matrix[4], matrix[5], matrix[6]),
            Vector3(matrix[8], matrix[9], matrix[10])),
        Vector3(matrix[12], matrix[13], matrix[14]));
}

[[nodiscard]] Projection godot_matrix(const SphChannelMatrix& matrix) {
    return Projection(
        Vector4(matrix.columns[0][0], matrix.columns[0][1], matrix.columns[0][2], matrix.columns[0][3]),
        Vector4(matrix.columns[1][0], matrix.columns[1][1], matrix.columns[1][2], matrix.columns[1][3]),
        Vector4(matrix.columns[2][0], matrix.columns[2][1], matrix.columns[2][2], matrix.columns[2][3]),
        Vector4(matrix.columns[3][0], matrix.columns[3][1], matrix.columns[3][2], matrix.columns[3][3]));
}

[[nodiscard]] Projection godot_matrix(const std::array<float, 16>& matrix) {
    return Projection(
        Vector4(matrix[0], matrix[1], matrix[2], matrix[3]),
        Vector4(matrix[4], matrix[5], matrix[6], matrix[7]),
        Vector4(matrix[8], matrix[9], matrix[10], matrix[11]),
        Vector4(matrix[12], matrix[13], matrix[14], matrix[15]));
}

CachedShader::~CachedShader() {
    if (auto* rendering = RenderingServer::get_singleton(); rendering && shader.is_valid()) {
        forget_shader_parameter_list(shader);
        render_churn::free_rid(*rendering, shader, render_churn::Owner::model_resource);
    }
}

GodotShaderCache::GodotShaderCache() : impl_(std::make_unique<Impl>()) {}
GodotShaderCache::~GodotShaderCache() = default;
GodotShaderCache::Stats GodotShaderCache::stats() const noexcept {
    return {impl_->entries.size(), impl_->source_bytes, impl_->refused_full};
}
GodotShaderCache::Memory GodotShaderCache::memory() const {
    Memory out{impl_->entries.size(), impl_->source_bytes, impl_->refused_full, 0U, 0U, 0U};
    for (const auto& [source, program] : impl_->entries) {
        static_cast<void>(source);
        if (!program) continue;
        out.uniform_entries += program->uniforms.size();
        out.uniform_vector_bytes += program->uniforms.capacity() * sizeof(ReflectedUniform);
        for (const ReflectedUniform& uniform : program->uniforms)
            out.uniform_characters += uniform.name.size() + uniform.hint_string.size();
    }
    return out;
}
GodotShaderCache::FlagCheck GodotShaderCache::flag_check() const {
    FlagCheck out{};
    for (const auto& [source, program] : impl_->entries) {
        if (!program) continue;
        ++out.shaders;
        out.uniforms += program->uniforms.size();
        for (const ReflectedUniform& uniform : program->uniforms) out.supplied += uniform.engine_supplied ? 1U : 0U;
        out.mismatches += engine_supplied_mismatches(source, program->uniforms);
    }
    return out;
}

namespace {

// The shared shader values the fogged legacy adapters and the translated materials read (distance_fog_source.hpp).
// Added once per process, before any shader that declares them compiles; the neutral values draw no fog. The process
// remembers that it added them: the engine lists the existing globals only inside the editor (elsewhere the call is an
// error and lists nothing), and adding a name twice is an error too.
void ensure_distance_fog_globals(RenderingServer& rendering) {
    [[maybe_unused]] static const bool added = [&rendering] {
        rendering.global_shader_parameter_add(StringName(std::string(distance_fog_source::vals_name).c_str()),
            RenderingServer::GLOBAL_VAR_TYPE_VEC2, Vector2(0.0F, 1.0F));
        rendering.global_shader_parameter_add(StringName(std::string(distance_fog_source::color_name).c_str()),
            RenderingServer::GLOBAL_VAR_TYPE_VEC3, Vector3(1.0F, 1.0F, 1.0F));
        rendering.global_shader_parameter_add(StringName(std::string(distance_fog_source::enabled_name).c_str()),
            RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0F);
        return true;
    }();
}

// The fogs of the renderers that draw a scene, and the values last written (the engine cannot be asked for them outside the
// editor). A renderer that adds its instances to another one's scene (the waypoint, highlight and compass helpers of a
// running battle) has no fog of its own and changes nothing here. Main thread only, as every renderer call.
lighting::SceneFogs scene_fogs;
lighting::FogGlobals written_distance_fog;

void write_distance_fog(RenderingServer& rendering) {
    const lighting::FogGlobals globals = scene_fogs.drawn();
    if (globals == written_distance_fog) return;
    written_distance_fog = globals;
    rendering.global_shader_parameter_set(StringName(std::string(distance_fog_source::vals_name).c_str()),
        Vector2(globals.vals.x, globals.vals.y));
    rendering.global_shader_parameter_set(StringName(std::string(distance_fog_source::color_name).c_str()),
        Vector3(globals.color[0], globals.color[1], globals.color[2]));
    rendering.global_shader_parameter_set(StringName(std::string(distance_fog_source::enabled_name).c_str()), globals.enabled);
}

// The shared cloud layer values (cloud_layer_source.hpp), added once per process like the fog's: the terrain shader declares
// them on every land map.
void ensure_cloud_layer_globals(RenderingServer& rendering) {
    [[maybe_unused]] static const bool added = [&rendering] {
        rendering.global_shader_parameter_add(StringName(std::string(cloud_layer_source::texture_name).c_str()),
            RenderingServer::GLOBAL_VAR_TYPE_SAMPLER2D, RID());
        rendering.global_shader_parameter_add(StringName(std::string(cloud_layer_source::u_name).c_str()),
            RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
        rendering.global_shader_parameter_add(StringName(std::string(cloud_layer_source::v_name).c_str()),
            RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
        return true;
    }();
}

// The clock of the water plane and the place of its mirror picture, one value however many tiles the plane has.
void ensure_water_globals(RenderingServer& rendering) {
    [[maybe_unused]] static const bool added = [&rendering] {
        rendering.global_shader_parameter_add(StringName("eawr_water_time"), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0F);
        for (const char* name : {"eawr_mirror_u", "eawr_mirror_v"}) {
            rendering.global_shader_parameter_add(StringName(name), RenderingServer::GLOBAL_VAR_TYPE_VEC3, Vector3());
        }
        return true;
    }();
}

// The cloud layers of the scenes that are alive; the last one is drawn. A scene takes its layer along when it goes, and a
// renderer without a layer (the helpers of a running battle) is not in the list. Main thread only, as every renderer call.
struct SceneCloud final {
    const void* scene{};
    RID texture;
    lighting::CloudCoordinates coordinates;
};
std::vector<SceneCloud> scene_clouds;

void write_cloud_coordinates(RenderingServer& rendering, const lighting::CloudCoordinates& at) {
    rendering.global_shader_parameter_set(StringName(std::string(cloud_layer_source::u_name).c_str()),
        Vector4(at.u[0], at.u[1], at.u[2], at.u[3]));
    rendering.global_shader_parameter_set(StringName(std::string(cloud_layer_source::v_name).c_str()),
        Vector4(at.v[0], at.v[1], at.v[2], at.v[3]));
}

void write_scene_cloud(RenderingServer& rendering) {
    const SceneCloud drawn = scene_clouds.empty() ? SceneCloud{} : scene_clouds.back();
    rendering.global_shader_parameter_set(StringName(std::string(cloud_layer_source::texture_name).c_str()), drawn.texture);
    write_cloud_coordinates(rendering, drawn.coordinates);
}

} // namespace

GodotRenderer::Impl::Impl(Node3D& owner, std::shared_ptr<GodotShaderCache> shaders, const bool attach_scene)
    : attach_scene_(attach_scene), owner_(owner), shader_cache_(std::move(shaders)) {
    if (attach_scene_) enable_pipeline_trace();
    if (detail::TextureCensusRegistry::enabled().load(std::memory_order_relaxed)) {
        detail::TextureCensusRenderers::instance().add(this);
        census_registered_ = true;
    }
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || owner_.get_world_3d().is_null() || owner_.get_viewport() == nullptr) {
        fail(diagnostic_codes::backend_unavailable,
            "Godot RenderingServer, world, or viewport is unavailable");
        return;
    }
    ensure_distance_fog_globals(*rendering);
    ensure_cloud_layer_globals(*rendering);
    ensure_water_globals(*rendering);
    // A new scene starts without fog, so one that never sets it (a land map with the default environment) cannot inherit
    // an earlier scene's.
    if (attach_scene_) set_distance_fog(std::nullopt);
    scenario_ = owner_.get_world_3d()->get_scenario();
    viewport_ = owner_.get_viewport()->get_viewport_rid();
    camera_ = rendering->camera_create();
    rendering->camera_set_perspective(camera_, 45.0F, 1.0F, 20000.0F);
    Transform3D fixed_camera;
    fixed_camera.origin = Vector3(0.0F, 420.0F, 1050.0F);
    fixed_camera = fixed_camera.looking_at(Vector3(), Vector3(0.0F, 1.0F, 0.0F));
    rendering->camera_set_transform(camera_, fixed_camera);
    view_transform_ = fixed_camera;
    if (!attach_scene_) return;
    rendering->viewport_attach_camera(viewport_, camera_);
    environment_ = rendering->environment_create();
    rendering->environment_set_background(environment_, RenderingServer::ENV_BG_COLOR);
    // The stored-value pass decodes the colour buffer once more after the
    // RenderingDevice clear, so there the clear colour is encoded once more.
    const auto background = [](const float linear) {
        const float stored = linear_to_srgb_component(linear);
        return stored_output::active() ? linear_to_srgb_component(stored) : stored;
    };
    rendering->environment_set_bg_color(environment_, Color(
        background(0.006F), background(0.008F), background(0.015F), 1.0));
    // Colour policy (docs/rendering.md): the linear tonemapper at exposure 1 /
    // white 1 and the environment's defaults, without glow, adjustments or
    // auto-exposure, so the output pixel is the stored value.
    rendering->environment_set_tonemap(
        environment_, RenderingServer::ENV_TONE_MAPPER_LINEAR, 1.0, 1.0);
    rendering->scenario_set_environment(scenario_, environment_);
    stored_compositor_ = stored_output::create(*rendering);
    if (stored_compositor_.compositor.is_valid()) {
        rendering->scenario_set_compositor(scenario_, stored_compositor_.compositor);
    }
}

GodotRenderer::Impl::~Impl() {
    fading_objects_ = {};
    follow_fading_objects();
    if (census_registered_) detail::TextureCensusRenderers::instance().remove(this);
    distance_band::cameras().erase(scenario_.get_id());
    if (attach_scene_) particle_culling::clear_camera(scenario_);
    // Fog bindings go first, while every material RID is still valid.
    disable_fog();
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return;
    scene_fogs.leave(this);
    write_distance_fog(*rendering);
    if (stream_) {
        for (const PooledTexture& unused : stream_->stop()) rendering->free_rid(unused.rid);
        stream_.reset();
    }
    batch_shutdown(*rendering);
    free_mirror(*rendering);
    for (const auto& [unit, quad] : diagnostic_quads_) {
        static_cast<void>(unit);
        if (quad.rid.is_valid()) rendering->free_rid(quad.rid);
    }
    if (diagnostic_quad_mesh_.is_valid()) rendering->free_rid(diagnostic_quad_mesh_);
    if (diagnostic_quad_material_.is_valid()) rendering->free_rid(diagnostic_quad_material_);
    if (diagnostic_quad_shader_.is_valid()) rendering->free_rid(diagnostic_quad_shader_);
    for (const auto& [entity, instance] : instances_) {
        static_cast<void>(entity);
        if (instance.rid.is_valid()) render_churn::record(render_churn::owner(instance.category_role), render_churn::Event::freed);
        if (instance.skeleton.is_valid()) render_churn::record(render_churn::owner(instance.category_role, true), render_churn::Event::freed);
        if (instance.rid.is_valid()) rendering->free_rid(instance.rid);
        if (instance.skeleton.is_valid() && !instance.shared_idle_skeleton) rendering->free_rid(instance.skeleton);
    }
    if (beacon_fill_material_.is_valid()) rendering->free_rid(beacon_fill_material_);
    if (beacon_fill_shader_.is_valid()) rendering->free_rid(beacon_fill_shader_);
    if (beacon_outline_material_.is_valid()) rendering->free_rid(beacon_outline_material_);
    if (beacon_outline_shader_.is_valid()) rendering->free_rid(beacon_outline_shader_);
    for (const auto& [key, silhouette] : silhouette_materials_) {
        static_cast<void>(key);
        if (silhouette.mark.is_valid()) rendering->free_rid(silhouette.mark);
        if (silhouette.draw.is_valid()) rendering->free_rid(silhouette.draw);
    }
    if (silhouette_held_material_.is_valid()) rendering->free_rid(silhouette_held_material_);
    if (silhouette_mark_shader_.is_valid()) rendering->free_rid(silhouette_mark_shader_);
    if (silhouette_draw_shader_.is_valid()) rendering->free_rid(silhouette_draw_shader_);
    for (const auto& item : preparing_) {
        rendering->free_rid(item.instance);
        if (item.skeleton.is_valid()) rendering->free_rid(item.skeleton);
    }
    for (const auto& [asset, resource] : resources_) {
        static_cast<void>(asset);
        free_resource(*rendering, resource);
    }
    // Before the layer's texture goes below.
    if (std::erase_if(scene_clouds, [this](const SceneCloud& cloud) { return cloud.scene == this; }) != 0U) write_scene_cloud(*rendering);
    for (const auto& [name, texture] : shared_textures_) {
        static_cast<void>(name);
        if (texture.is_valid()) render_churn::free_rid(*rendering, texture, render_churn::Owner::model_resource);
    }
    for (const detail::GpuItem& item : shared_gpu_items_) detail::gpu_memory_ledger().remove(item);
    for (const auto& [owner_kind, name, item] : shared_census_)
        detail::TextureCensusRegistry::instance().remove(this, owner_kind, name, item);
    // Every resource released its pool references above; nothing is left
    // unless a reference was lost, and then the texture still goes.
    const std::uint64_t frame = drawn_frame();
    for (const auto& [key, pooled] : texture_pool_) {
        static_cast<void>(key);
        if (pooled.rid.is_valid()) render_churn::free_rid(*rendering, pooled.rid, render_churn::Owner::model_resource);
        detail::texture_budget().remove(pooled.item.bytes, frame);
    }
    if (camera_.is_valid()) render_churn::free_rid(*rendering, camera_, render_churn::Owner::scene_resource);
    if (sky_cube_.is_valid()) render_churn::free_rid(*rendering, sky_cube_, render_churn::Owner::scene_resource);
    for (RID& unbound : unbound_textures_) {
        if (unbound.is_valid()) render_churn::free_rid(*rendering, unbound, render_churn::Owner::scene_resource);
    }
    if (environment_.is_valid()) render_churn::free_rid(*rendering, environment_, render_churn::Owner::scene_resource);
    stored_output::release(*rendering, stored_compositor_);
    if (sun_instance_.is_valid()) render_churn::free_rid(*rendering, sun_instance_, render_churn::Owner::scene_resource);
    if (sun_light_.is_valid()) render_churn::free_rid(*rendering, sun_light_, render_churn::Owner::scene_resource);
}

void GodotRenderer::Impl::apply_lighting_params(RenderingServer& rendering, const RID& material) const {
    if (lighting_) {
        rendering.material_set_param(material, StringName("eawr_sph_r"), godot_matrix(lighting_->sph[0]));
        rendering.material_set_param(material, StringName("eawr_sph_g"), godot_matrix(lighting_->sph[1]));
        rendering.material_set_param(material, StringName("eawr_sph_b"), godot_matrix(lighting_->sph[2]));
        rendering.material_set_param(material, StringName("eawr_sph_fill_r"), godot_matrix(lighting_->sph_fill[0]));
        rendering.material_set_param(material, StringName("eawr_sph_fill_g"), godot_matrix(lighting_->sph_fill[1]));
        rendering.material_set_param(material, StringName("eawr_sph_fill_b"), godot_matrix(lighting_->sph_fill[2]));
        rendering.material_set_param(material, StringName("eawr_light_ambient"),
            Vector3(lighting_->ambient[0], lighting_->ambient[1], lighting_->ambient[2]));
        rendering.material_set_param(material, StringName("eawr_light_diffuse"),
            Vector3(lighting_->sun_diffuse[0], lighting_->sun_diffuse[1], lighting_->sun_diffuse[2]));
        rendering.material_set_param(material, StringName("eawr_light_direction"),
            Vector3(lighting_->toward_light[0], lighting_->toward_light[1], lighting_->toward_light[2]));
        rendering.material_set_param(material, StringName("eawr_light_specular"),
            Vector3(lighting_->specular[0], lighting_->specular[1], lighting_->specular[2]));
        rendering.material_set_param(material, StringName("eawr_shadow_floor"),
            Vector3(lighting_->shadow_floor[0], lighting_->shadow_floor[1], lighting_->shadow_floor[2]));
    }
    apply_ambient_params(rendering, material);
}


void GodotRenderer::Impl::apply_ambient_params(RenderingServer& rendering, const RID& material) const {
    if (ambient_) rendering.material_set_param(material, StringName("eawr_light_ambient"),
        Vector3((*ambient_)[0], (*ambient_)[1], (*ambient_)[2]));
}

void GodotRenderer::Impl::set_ambient_light(const std::array<float, 3>& rgb) {
    if (!std::all_of(rgb.begin(), rgb.end(), [](const float value) { return std::isfinite(value); })) return;
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || ambient_ == rgb) return;
    ambient_ = rgb;
    apply_translation_lighting();
    for (const auto& [asset, resource] : resources_) {
        static_cast<void>(asset);
        if (resource.material.is_valid()) apply_ambient_params(*rendering, resource.material);
    }
    for (const auto& [asset, consumer] : fog_consumers_) {
        static_cast<void>(asset);
        if (consumer.material.is_valid()) apply_ambient_params(*rendering, consumer.material);
    }
}

void GodotRenderer::Impl::set_distance_fog(const std::optional<lighting::DistanceFog>& fog) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return;
    ensure_distance_fog_globals(*rendering);
    const lighting::FogGlobals globals = lighting::fog_globals(fog);
    effect_fog_ = lighting::effect_fog_vals(fog); // the range also with the fog off; `globals` holds the switch
    apply_translation_fog();
    scene_fogs.set(this, globals);
    write_distance_fog(*rendering);
}

std::optional<std::string> GodotRenderer::Impl::distance_fogged(
    const std::string_view source, const std::string_view program) const {
    if (!lighting::program_fades_to_fog(program)) return std::nullopt;
    return distance_fog_source::fogged(source, fog_curves_.curve(program));
}

core::Result<void> GodotRenderer::Impl::set_cloud_layer(
    const assets::Texture& texture, const lighting::EffectCloudReaders& readers) {
    const auto own = std::find_if(scene_clouds.begin(), scene_clouds.end(),
        [this](const SceneCloud& cloud) { return cloud.scene == this; });
    // Each texture stays registered, so a change back to an earlier light uploads nothing.
    const std::string name = "map-clouds" + (own == scene_clouds.end() ? std::string() : ":" + texture.source.logical_path);
    if (!shared_textures_.contains(name)) {
        if (auto registered = register_shared_texture(name, texture); !registered) return registered;
    }
    const RID target = shared_textures_.find(name)->second;
    if (own == scene_clouds.end()) {
        cloud_readers_ = readers;
        scene_clouds.push_back({this, target, {}});
    } else {
        own->texture = target;
    }
    write_scene_cloud(*RenderingServer::get_singleton());
    return core::Result<void>::success();
}

void GodotRenderer::Impl::set_cloud_coordinates(const lighting::CloudCoordinates& coordinates) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    const auto own = std::find_if(scene_clouds.begin(), scene_clouds.end(),
        [this](const SceneCloud& cloud) { return cloud.scene == this; });
    if (!rendering || own == scene_clouds.end() || own->coordinates == coordinates) return;
    own->coordinates = coordinates;
    cloud_coordinates_ = coordinates;
    if (translation_) apply_translation_weather();
    if (&*own == &scene_clouds.back()) write_cloud_coordinates(*rendering, coordinates);
}

void GodotRenderer::Impl::apply_wind_params(
    RenderingServer& rendering, const RID& material, const MaterialDescription& source) const {
    if (!wind_ || !legacy::reads_wind(source)) return;
    rendering.material_set_param(material, StringName("eawr_wind"),
        Vector3(wind_->wind[0], wind_->wind[1], wind_->wind[2]));
    rendering.material_set_param(material, StringName("eawr_scene_time"), wind_->scene_time);
}

void GodotRenderer::Impl::set_wind(const GodotRenderer::WindState& wind) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || (wind_ && *wind_ == wind)) return;
    const bool blows_anew = !wind_ || wind_->wind != wind.wind;
    wind_ = wind;
    if (blows_anew) for (auto& [entity, instance] : instances_) { // G-10; the wind of a map changes with its weather only
        const auto resource = resources_.find(instance.asset_id);
        if (resource == resources_.end() || !(resource->second.clump_tip > 0.0F) || !instance.rid.is_valid()) continue;
        instance.wind_push = wind_push(resource->second);
        if (!instance.batch_group) send_place(*rendering, instance);
    }
    if (translation_) apply_translation_weather();
    for (const auto& [asset, resource] : resources_) {
        if (resource.material.is_valid()) apply_wind_params(*rendering, resource.material, resource.description);
        const auto consumer = fog_consumers_.find(asset);
        if (consumer != fog_consumers_.end() && consumer->second.shader.is_valid()) {
            apply_wind_params(*rendering, consumer->second.material, resource.description);
        }
    }
}

void GodotRenderer::Impl::set_scene_bloom(const std::optional<lighting::bloom::SceneBloom>& bloom) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !stored_compositor_.bloom.is_valid()) return;
    scene_bloom::configure(*rendering, stored_compositor_.bloom, bloom);
    scene_bloom_active_ = bloom.has_value();
}

void GodotRenderer::Impl::set_lighting(const GodotRenderer::LightingState& lighting) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !scenario_.is_valid()) return;
    // RenderingServer cannot restore an unset light parameter. Replace a
    // previously tuned light when a later scene requests the defaults.
    if (lighting_ && ((lighting_->shadow_bias && !lighting.shadow_bias)
                      || (lighting_->shadow_normal_bias && !lighting.shadow_normal_bias)
                      || (lighting_->shadow_blur && !lighting.shadow_blur))) {
        if (sun_instance_.is_valid()) render_churn::free_rid(*rendering, sun_instance_, render_churn::Owner::scene_resource);
        if (sun_light_.is_valid()) render_churn::free_rid(*rendering, sun_light_, render_churn::Owner::scene_resource);
        sun_instance_ = RID();
        sun_light_ = RID();
    }
    // Every material is configured under the lighting current at that moment, so a repeat of the values the materials
    // read (the compose of each arriving slot sets the same lighting again, only its shadow distance moves) leaves them
    // as they are: the pass over every resource and fog consumer is skipped, the light below is still updated.
    const bool materials_need = detail::materials_need_lighting(lighting_, lighting);
    const bool shadow_change = (lighting_ && lighting_->shadows) != lighting.shadows;
    if (!lighting_ || lighting_->toward_light != lighting.toward_light) light_axis_stale_ = true;
    lighting_ = lighting;
    view_changed(*rendering); // how far a shadow reaches follows the light
    apply_translation_lighting();
    if (shadow_change && translation_)
        for (const auto& [asset, resource] : resources_)
            if (resource.material.is_valid() && batch_translated_asset(asset)) translated_shadows(*rendering, asset);
    if (materials_need) {
        for (const auto& [asset, resource] : resources_) {
            static_cast<void>(asset);
            if (!resource.material.is_valid()) continue;
            apply_lighting_params(*rendering, resource.material);
            apply_light_lobe_params(*rendering, resource.material, resource.description);
            // An object that fades has the same shadow colour as a solid one (SAC-33).
            if (resource.second && resource.second->material.is_valid()) apply_lighting_params(*rendering, resource.second->material);
        }
        for (const auto& [asset, consumer] : fog_consumers_) {
            if (!consumer.shader.is_valid()) continue;
            apply_lighting_params(*rendering, consumer.material);
            const auto resource = resources_.find(asset);
            if (resource != resources_.end()) {
                apply_light_lobe_params(*rendering, consumer.material, resource->second.description);
            }
        }
    }
    if (!attach_scene_) return;
    if (!sun_light_.is_valid()) {
        sun_light_ = rendering->directional_light_create();
        sun_instance_ = rendering->instance_create2(sun_light_, scenario_);
    }
    rendering->light_set_color(sun_light_, Color(1.0F, 1.0F, 1.0F));
    rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_ENERGY, 1.0);
    switch (lighting.shadow_layout) {
    case GodotRenderer::ShadowLayout::orthogonal:
        rendering->light_directional_set_shadow_mode(
            sun_light_, RenderingServer::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL);
        break;
    case GodotRenderer::ShadowLayout::parallel_2_splits:
        rendering->light_directional_set_shadow_mode(
            sun_light_, RenderingServer::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_2_SPLITS);
        break;
    case GodotRenderer::ShadowLayout::parallel_4_splits:
        rendering->light_directional_set_shadow_mode(
            sun_light_, RenderingServer::LIGHT_DIRECTIONAL_SHADOW_PARALLEL_4_SPLITS);
        break;
    }
    if (lighting.shadow_layout != GodotRenderer::ShadowLayout::orthogonal) {
        rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_SPLIT_1_OFFSET,
            lighting.shadow_split_offsets[0]);
        rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_SPLIT_2_OFFSET,
            lighting.shadow_split_offsets[1]);
        rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_SPLIT_3_OFFSET,
            lighting.shadow_split_offsets[2]);
    }
    rendering->light_directional_set_blend_splits(sun_light_, lighting.shadow_blend_splits);
    rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_MAX_DISTANCE,
        lighting.shadow_max_distance);
    detail::apply_shadow_settings_if_enabled(lighting.shadows, [&] {
        apply_directional_shadow_settings(*rendering, lighting);
    });
    if (lighting.shadow_bias) {
        rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_BIAS, *lighting.shadow_bias);
    }
    if (lighting.shadow_normal_bias) {
        rendering->light_set_param(
            sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_NORMAL_BIAS, *lighting.shadow_normal_bias);
    }
    if (lighting.shadow_blur) {
        rendering->light_set_param(sun_light_, RenderingServer::LIGHT_PARAM_SHADOW_BLUR, *lighting.shadow_blur);
    }
    rendering->light_set_shadow(sun_light_, lighting.shadows);
    const Vector3 toward(lighting.toward_light[0], lighting.toward_light[1], lighting.toward_light[2]);
    // A directional light shines along its local -Z.
    const Vector3 travel = -toward.normalized();
    const Vector3 up = std::abs(travel.y) > 0.99F ? Vector3(0.0F, 0.0F, 1.0F) : Vector3(0.0F, 1.0F, 0.0F);
    Transform3D transform;
    transform = transform.looking_at(travel, up);
    rendering->instance_set_transform(sun_instance_, transform);
    orient_mirror_sun(transform);
}

void GodotRenderer::Impl::set_shadows_enabled(const bool enabled) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !sun_light_.is_valid()) return;
    detail::apply_shadow_settings_if_enabled(enabled && lighting_.has_value(), [&] {
        apply_directional_shadow_settings(*rendering, *lighting_);
    });
    rendering->light_set_shadow(sun_light_, enabled);
}

void GodotRenderer::Impl::set_casts_shadows(const sim::AssetId asset_id, const bool casts) {
    if (casts) non_casting_.erase(asset_id);
    else non_casting_.insert(asset_id);
    batch_mark_asset(asset_id);
}

void GodotRenderer::Impl::set_shadow_only(const sim::AssetId asset_id, const bool shadow_only) {
    if (shadow_only) shadow_only_.insert(asset_id);
    else shadow_only_.erase(asset_id);
    batch_mark_asset(asset_id);
}

void GodotRenderer::Impl::set_camera(const FixedCamera& authored_camera) {
    // The Godot camera, its culling and the translated shaders see the depth range Godot can project (EAWR-RENDER-0009).
    FixedCamera camera = authored_camera;
    camera.far_plane = godot_far_plane(authored_camera.near_plane, authored_camera.far_plane);
    if (camera.far_plane != authored_camera.far_plane && !depth_clamp_noted_) {
        depth_clamp_noted_ = true;
        UtilityFunctions::print(String("EAWR-RENDER-0009 [warning] camera depth range near ")
            + String::num(authored_camera.near_plane) + " far " + String::num(authored_camera.far_plane)
            + " is deeper than the " + String::num(max_depth_ratio) + " ratio Godot can project; far ended at "
            + String::num(camera.far_plane));
    }
    if (translation_) set_translation_camera(camera);
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !camera_.is_valid()) return;
    rendering->camera_set_perspective(
        camera_, camera.vertical_fov_degrees, camera.near_plane, camera.far_plane);
    Transform3D camera_transform;
    camera_transform.origin = Vector3(camera.eye[0], camera.eye[1], camera.eye[2]);
    camera_transform = camera_transform.looking_at(
        Vector3(camera.target[0], camera.target[1], camera.target[2]),
        Vector3(camera.up[0], camera.up[1], camera.up[2]));
    rendering->camera_set_transform(camera_, camera_transform);
    if (attach_scene_) particle_culling::set_camera(scenario_, camera);
    view_transform_ = camera_transform;
    // The hull groups' upload culls members against this camera (renderer_batching.cpp). The aspect is the larger of the
    // authored one and the window's, and ViewCull widens the frustum, so a stretched or resized window stays covered.
    {
        float aspect = static_cast<float>(camera.width) / static_cast<float>(std::max<std::uint32_t>(camera.height, 1U));
        if (const auto* viewport = owner_.get_viewport(); viewport != nullptr) {
            const Vector2 size = viewport->get_visible_rect().size;
            if (size.y > 0.0F) aspect = std::max(aspect, static_cast<float>(size.x / size.y));
        }
        const std::array<float, 13> numbers{camera.eye[0], camera.eye[1], camera.eye[2], camera.target[0], camera.target[1],
            camera.target[2], camera.up[0], camera.up[1], camera.up[2], camera.vertical_fov_degrees, aspect,
            camera.near_plane, camera.far_plane};
        if (!view_cull_ || numbers != view_numbers_) {
            view_numbers_ = numbers;
            reach_view_ = lighting::caster_reach::View{camera.eye, camera.target, camera.up,
                std::tan(static_cast<double>(camera.vertical_fov_degrees) * 0.5 * 0.017453292519943295), static_cast<double>(aspect),
                static_cast<double>(camera.near_plane), static_cast<double>(camera.far_plane)};
            view_cull_.emplace(camera.eye, camera.target, camera.up,
                std::tan(camera.vertical_fov_degrees * 0.5F * 0.017453292519943295F), aspect);
            stream_wide_.emplace(camera.eye, camera.target, camera.up,
                2.0F * std::tan(camera.vertical_fov_degrees * 0.5F * 0.017453292519943295F), aspect);
            if (mirror_) aim_mirror(camera, aspect);
            view_changed(*rendering);
        }
    }
    if (render_categories::ablation != "off") {
        distance_band::cameras().insert_or_assign(scenario_.get_id(), camera);
        update_diagnostic_instances(*rendering);
    }
    if (billboard_candidates_stale_) {
        billboard_candidates_.clear();
        for (const auto& [entity, instance] : instances_) note_billboard_candidate(entity, instance.asset_id);
        billboard_candidates_stale_ = false;
    }
    for (auto candidate = billboard_candidates_.begin(); candidate != billboard_candidates_.end();) {
        const auto instance = instances_.find(*candidate);
        const auto resource = instance == instances_.end() ? resources_.end() : resources_.find(instance->second.asset_id);
        if (resource == resources_.end() || resource->second.billboard_modes.empty()) {
            candidate = billboard_candidates_.erase(candidate);
            continue;
        }
        refresh_billboards(*rendering, instance->first, instance->second, resource->second);
        ++candidate;
    }
}

void GodotRenderer::Impl::note_billboard_candidate(const sim::EntityId entity, const sim::AssetId asset) {
    const auto resource = resources_.find(asset);
    if (resource != resources_.end() && !resource->second.billboard_modes.empty()) billboard_candidates_.insert(entity);
}

[[nodiscard]] core::Result<CaptureResult> GodotRenderer::Impl::capture(const FixedCamera& camera) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering || !camera_.is_valid()) {
        return core::Result<CaptureResult>::failure(make_diagnostic(
            diagnostic_codes::capture_failed, "capture camera is unavailable"));
    }
    set_camera(camera);
    const Ref<ViewportTexture> viewport_texture = owner_.get_viewport()->get_texture();
    const Ref<Image> image = viewport_texture.is_valid() ? viewport_texture->get_image() : Ref<Image>();
    if (image.is_null() || image->is_empty()) {
        return core::Result<CaptureResult>::failure(make_diagnostic(
            diagnostic_codes::capture_failed, "Godot returned an empty viewport image"));
    }
    const PackedByteArray packed = image->save_png_to_buffer();
    if (packed.is_empty()) {
        return core::Result<CaptureResult>::failure(make_diagnostic(
            diagnostic_codes::capture_failed, "Godot failed to encode fixed-camera PNG"));
    }
    std::vector<std::byte> png_bytes(static_cast<std::size_t>(packed.size()));
    std::memcpy(png_bytes.data(), packed.ptr(), png_bytes.size());
    return core::Result<CaptureResult>::success(CaptureResult{
        .png_bytes = std::move(png_bytes),
        .width = static_cast<std::uint32_t>(image->get_width()),
        .height = static_cast<std::uint32_t>(image->get_height()),
    });
}

[[nodiscard]] BackendInfo GodotRenderer::Impl::read_backend_info() {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) return {"Godot", "unavailable", {}, {}, {}};
    // The running method: --rendering-method overrides the project setting.
    return {
        "Godot 4.7.2-stable",
        utf8(rendering->get_current_rendering_method()),
        utf8(rendering->get_video_adapter_vendor()),
        utf8(rendering->get_video_adapter_name()),
        utf8(rendering->get_video_adapter_api_version()),
    };
}

[[nodiscard]] core::Diagnostic GodotRenderer::Impl::make_diagnostic(
    const std::string_view code, std::string message) const {
    const BackendInfo& info = backend_;
    if (!info.adapter_name.empty()) {
        message += " [" + info.rendering_method + "; " + info.adapter_vendor + " "
            + info.adapter_name + "; " + info.driver_api + "]";
    }
    return core::Diagnostic{
        .code = std::string(code),
        .severity = core::Severity::error,
        .message = std::move(message),
        .logical_path = std::nullopt,
        .line = std::nullopt,
        .column = std::nullopt,
        .source_id = std::string("presentation.godot"),
    };
}

// fail(), returning the recorded diagnostic.
[[nodiscard]] core::Diagnostic GodotRenderer::Impl::pushed(const std::string_view code, std::string message) {
    core::Diagnostic diagnostic = make_diagnostic(code, std::move(message));
    diagnostics_.push(diagnostic);
    return diagnostic;
}

[[nodiscard]] core::Result<void> GodotRenderer::Impl::failure(const std::string_view code, std::string message) {
    core::Diagnostic diagnostic = make_diagnostic(code, std::move(message));
    diagnostics_.push(diagnostic);
    return core::Result<void>::failure(std::move(diagnostic));
}

GodotRenderer::GodotRenderer(Node3D& host, std::shared_ptr<GodotShaderCache> shaders, const bool attach_scene)
    : impl_(std::make_unique<Impl>(host, std::move(shaders), attach_scene)) {}
GodotRenderer::~GodotRenderer() = default;
GodotRenderer::GodotRenderer(GodotRenderer&&) noexcept = default;
GodotRenderer& GodotRenderer::operator=(GodotRenderer&&) noexcept = default;

core::Result<void> GodotRenderer::upload(
    const sim::AssetId asset_id,
    const assets::Model& model,
    const assets::Texture& texture,
    const MaterialDescription& material) {
    if (assets::geometry_stripped(model)) {
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::upload_failed),
            .message = "renderer upload was handed a geometry-stripped emitter metadata model",
            .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    }
    return impl_->upload(asset_id, model, texture, material);
}

core::Result<void> GodotRenderer::upload(
    const sim::AssetId asset_id,
    const assets::Model& model,
    const assets::Texture& texture,
    const MaterialDescription& material,
    const std::span<const BindingTexture> binding_textures) {
    if (assets::geometry_stripped(model)) {
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::upload_failed),
            .message = "renderer upload was handed a geometry-stripped emitter metadata model",
            .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    }
    return impl_->upload(asset_id, model, texture, material, binding_textures);
}

core::Result<void> GodotRenderer::upload(
    const sim::AssetId asset_id, const ModelUpload& model,
    const assets::Texture& texture, const MaterialDescription& material,
    const std::span<const BindingTexture> binding_textures) {
    return upload_model(asset_id, model, texture, material, binding_textures, {});
}

core::Result<void> GodotRenderer::upload_cached(
    const sim::AssetId asset_id, const ModelUpload& model,
    const std::shared_ptr<const assets::Texture>& texture, const MaterialDescription& material,
    const std::span<const BindingTexture> binding_textures, ComposeTextureCache* compose) {
    if (!texture) {
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::upload_failed),
            .message = "renderer upload has a missing cached texture",
            .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    }
    return upload_model(asset_id, model, *texture, material, binding_textures, texture, compose);
}

core::Result<void> GodotRenderer::upload_model(
    const sim::AssetId asset_id, const ModelUpload& model, const assets::Texture& texture,
    const MaterialDescription& material, const std::span<const BindingTexture> binding_textures,
    const std::shared_ptr<const assets::Texture>& cached, ComposeTextureCache* compose) {
    if (model.valid() && assets::geometry_stripped(model.view().original)) {
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::upload_failed),
            .message = "renderer upload was handed a geometry-stripped emitter metadata model",
            .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    }
    if (!model.valid()) {
        return core::Result<void>::failure({.code = std::string(diagnostic_codes::upload_failed),
            .message = "renderer upload has a missing model or invalid surface selection",
            .logical_path = std::nullopt, .line = std::nullopt, .column = std::nullopt, .source_id = std::nullopt});
    }
    return impl_->upload(asset_id, model.view(), texture, material, binding_textures, model, cached, compose);
}

core::Result<void> GodotRenderer::register_shared_texture(
    const std::string_view name, const assets::Texture& texture) {
    return impl_->register_shared_texture(name, texture);
}

GodotRenderer::TextureArrayStorage GodotRenderer::texture_array_storage(const PreparedTextureArray& prepared) noexcept {
    return Impl::texture_array_storage(prepared);
}

std::shared_ptr<GodotRenderer::PreparedTextureArray> GodotRenderer::prepare_texture_array(
    std::vector<assets::Texture> layers, const std::uint32_t edge, const unsigned threads, const TextureArrayStorage storage,
    const std::size_t allowed_work) {
    return Impl::prepare_texture_array(std::move(layers), edge, threads, storage, allowed_work);
}

core::Result<void> GodotRenderer::register_prepared_texture_array(
    const std::string_view name, const std::shared_ptr<PreparedTextureArray>& prepared) {
    return impl_->register_prepared_texture_array(name, prepared);
}

core::Result<void> GodotRenderer::register_shared_pair(const std::string_view array_name,
    const std::shared_ptr<PreparedTextureArray>& prepared, const std::string_view texture_name, const assets::Texture& texture,
    const PairRefusal refusal) {
    return impl_->register_shared_pair(array_name, prepared, texture_name, texture, refusal);
}

std::size_t GodotRenderer::shared_texture_count() const noexcept { return impl_->shared_texture_count(); }

void GodotRenderer::set_texture_sharing(const bool enabled) noexcept { detail::texture_sharing() = enabled; }
void GodotRenderer::set_texture_stream(const bool enabled) noexcept { texture_stream_enabled() = enabled; }
void GodotRenderer::stream_uploads(const bool units) noexcept { impl_->stream_uploads_ = units; }
void GodotRenderer::prefetch_textures(const std::span<const sim::AssetId> assets) {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !texture_stream_enabled()) return;
    // GM-05: demand residency decides which live arrivals can stay on the device.
    if (impl_->play_uploads_ && impl_->residency_.active()) return;
    for (const sim::AssetId asset : assets) {
        if (!impl_->stream_pending_.contains(asset)) continue;
        impl_->stream_request(*rendering, impl_->resources_.at(asset), false, impl_->play_uploads_);
    }
}

void GodotRenderer::prewarm_textures(const std::span<const sim::AssetId> assets) {
    auto* rendering = RenderingServer::get_singleton();
    if (!rendering || !texture_stream_enabled() || impl_->residency_.active() || impl_->stream_pending_.empty()) return;
    Impl::Stream::Batch batch;
    for (const sim::AssetId asset : assets) {
        if (!impl_->stream_pending_.contains(asset)) continue;
        const auto add = [&](const detail::TextureRecipe& recipe) {
            const auto& item = recipe.item();
            const Impl::Stream::Key key{item.key, item.check};
            if (impl_->texture_pool_.contains(key)) return;
            auto [entry, inserted] = batch.try_emplace(key);
            if (inserted) {
                entry->second.bytes = item.bytes;
                entry->second.job = Impl::stream_job(*rendering, recipe);
            }
            entry->second.assets.insert(asset);
        };
        const auto& recipe = *impl_->resources_.at(asset).recipe;
        add(*recipe.texture);
        for (const auto& binding : recipe.bindings) add(*binding.second);
    }
    if (batch.empty()) return;
    const auto memory = gpu_memory();
    const auto held = std::max(memory.device_total,
        memory.textures.live_bytes + memory.texture_arrays.live_bytes + memory.meshes.live_bytes);
    if (!impl_->stream_) impl_->stream_ = std::make_unique<Impl::Stream>();
    const auto count = batch.size();
    if (impl_->stream_->prewarm(std::move(batch), detail::texture_budget(), held, Impl::drawn_frame(),
            [](const Impl::PooledTexture& texture) { return texture.item.bytes; },
            [](const Impl::PooledTexture& texture) {
                if (auto* server = RenderingServer::get_singleton()) server->free_rid(texture.rid);
            }, Impl::drawn_frame))
        impl_->stream_requested_ += count;
}

void GodotRenderer::set_device_memory_override(const std::uint64_t bytes) { detail::texture_budget().set_override(bytes); }

void GodotRenderer::set_memory_rule(const bool on) { detail::texture_budget().set_keep_loaded(on); }

bool GodotRenderer::memory_rule() { return detail::texture_budget().keeps_loaded(); }

void GodotRenderer::plan_battle_memory(const std::uint64_t overflow_bytes, const std::uint32_t texture_drop) {
    detail::texture_budget().plan(overflow_bytes, texture_drop);
}

void GodotRenderer::disable_texture_budget() { detail::texture_budget().disable(); }

void GodotRenderer::set_texture_mip_drop(const std::uint32_t levels) { detail::texture_budget().set_minimum_drop(levels); }

GodotRenderer::GpuMemory GodotRenderer::gpu_memory(const bool wait) {
    const detail::GpuTotals totals = detail::gpu_memory_ledger().totals();
    const auto category = [&](const detail::GpuCategory which) {
        const detail::GpuCategoryTotals& item = totals[static_cast<std::size_t>(which)];
        return GpuMemoryCategory{item.live, item.live_bytes, item.unique, item.unique_bytes,
            item.compressed_bytes, item.uncompressed_bytes, item.uploads, item.reuses};
    };
    GpuMemory memory{category(detail::GpuCategory::texture), category(detail::GpuCategory::texture_array),
        category(detail::GpuCategory::mesh)};
    const detail::TextureBudget::State budget = detail::texture_budget().state();
    const auto residency = detail::ResourceResidency::facts();
    memory.deferred = residency.deferred;
    memory.admissions = residency.admissions;
    memory.evictions = residency.evictions;
    memory.dormant = residency.dormant;
    memory.admission_failures = residency.admission_failures;
    memory.budget = {budget.device_bytes, budget.source, budget.texture_budget, budget.other_bytes, budget.resident_bytes,
        budget.drop, budget.minimum_drop, budget.downsized, budget.over_budget, budget.rebuild_failures,
        budget.constrained, budget.keeps_loaded, budget.keeps_loaded ? budget.overflow_bytes : 0,
        budget.keeps_loaded ? budget.planned_drop : 0};
    if (RenderingServer* rendering = RenderingServer::get_singleton()) {
        memory.device_textures = rendering->get_rendering_info(RenderingServer::RENDERING_INFO_TEXTURE_MEM_USED);
        memory.device_buffers = rendering->get_rendering_info(RenderingServer::RENDERING_INFO_BUFFER_MEM_USED);
        memory.device_total = rendering->get_rendering_info(RenderingServer::RENDERING_INFO_VIDEO_MEM_USED);
        const detail::DeviceBlocks blocks = detail::sample_device_blocks(wait);
        memory.blocks_used = blocks.used;
        memory.blocks_taken = blocks.taken;
        memory.blocks_taken_system = blocks.taken_system;
    }
    return memory;
}

core::Result<void> GodotRenderer::retain(const sim::AssetId asset_id) {
    return impl_->retain(asset_id);
}

core::Result<void> GodotRenderer::release(const sim::AssetId asset_id) {
    auto result = impl_->release(asset_id);
    if (impl_->translation_ && !impl_->resources_.contains(asset_id)) impl_->retire_translation(asset_id);
    return result;
}

std::vector<ResourceReference> GodotRenderer::resources() const { return impl_->resources(); }

struct GodotRenderer::PreparedSkinPose::Data final {
    std::shared_ptr<const SkinPosePalette<Transform3D>> palette;
};

GodotRenderer::PreparedSkinPose GodotRenderer::prepare_skin_pose(
    const std::span<const animation::BonePose> bones, SkinPoseWork* work) {
    PreparedSkinPose result;
    auto palette = prepare_skin_palette<Transform3D>(bones,
        [](const animation::Matrix& matrix) { return transform_from(matrix); }, work);
    if (palette) result.data_ = std::make_shared<const PreparedSkinPose::Data>(std::move(palette));
    return result;
}

bool GodotRenderer::same_skin_pose(const PreparedSkinPose& left, const PreparedSkinPose& right) noexcept {
    if (!left.data_ || !right.data_ || !left.data_->palette || !right.data_->palette) return false;
    if (left.data_ == right.data_ || left.data_->palette == right.data_->palette) return true;
    const auto& a = *left.data_->palette;
    const auto& b = *right.data_->palette;
    // Bytes, not ==: -0 and +0 compare equal but are different uploads, and a NaN never reaches a palette.
    return a.palette.size() == b.palette.size() && a.model_transforms.size() == b.model_transforms.size()
        && std::memcmp(a.palette.data(), b.palette.data(), a.palette.size() * sizeof(animation::Matrix)) == 0
        && std::memcmp(a.model_transforms.data(), b.model_transforms.data(),
               a.model_transforms.size() * sizeof(Transform3D)) == 0;
}

core::Result<void> GodotRenderer::set_prepared_skin_pose(const sim::EntityId entity_id,
    const sim::AssetId asset_id, const PreparedSkinPose& pose, const std::uint64_t shared_idle_group) {
    return impl_->set_prepared_skin_pose(entity_id, asset_id, pose.data_ ? pose.data_->palette : nullptr, shared_idle_group);
}

void GodotRenderer::begin_skin_batch(const bool enabled) {
    impl_->begin_skin_batch(enabled);
}

void GodotRenderer::prepare_shared_idle_surface(const std::uint64_t group,
    const sim::EntityId entity, const sim::AssetId asset) {
    impl_->prepare_shared_idle_surface(group, entity, asset);
}

SkinPoseWork GodotRenderer::end_skin_batch() {
    return impl_->end_skin_batch();
}

std::array<std::uint64_t, 9> GodotRenderer::idle_skin_disturbance_reasons() const {
    return impl_->idle_reasons_;
}

void GodotRenderer::take_idle_skin_disturbance(std::vector<std::uint64_t>& groups) {
    groups.insert(groups.end(), impl_->idle_disturbed_.begin(), impl_->idle_disturbed_.end());
    impl_->idle_disturbed_.clear();
}

core::Result<void> GodotRenderer::set_skin_pose(
    const sim::EntityId entity_id,
    const sim::AssetId asset_id,
    const std::span<const animation::BonePose> bones) {
    return impl_->set_skin_pose(entity_id, asset_id, bones);
}

std::vector<GodotRenderer::SkinBindingEvidence> GodotRenderer::skin_bindings() const {
    return impl_->skin_bindings();
}

std::vector<GodotRenderer::SubmissionEvidence> GodotRenderer::submission_evidence() const {
    return impl_->submission_evidence();
}

std::size_t GodotRenderer::instance_count() const noexcept { return impl_->instance_count(); }

GodotRenderer::SubmitWork GodotRenderer::submit_work() const noexcept { return impl_->submit_work(); }

void GodotRenderer::clear_skin_pose(const sim::EntityId entity_id) {
    impl_->clear_skin_pose(entity_id);
}
void GodotRenderer::copy_instance_pose(const sim::EntityId source, const sim::EntityId target,
                                     const float light_factor) {
    impl_->copy_instance_pose(source, target, light_factor);
}
void GodotRenderer::forget_instance_pose(const sim::EntityId entity_id) {
    impl_->forget_instance_pose(entity_id);
}

std::span<const std::uint8_t> GodotRenderer::skin_geometry_bones_view(const sim::AssetId asset_id) const {
    return impl_->skin_geometry_bones_view(asset_id);
}

std::vector<std::uint8_t> GodotRenderer::skin_geometry_bones(const sim::AssetId asset_id) const {
    return impl_->skin_geometry_bones(asset_id);
}

void GodotRenderer::set_billboard_light(const sim::AssetId asset_id,
                                       const std::array<float, 3>& toward_light) {
    impl_->set_billboard_light(asset_id, toward_light);
}

core::Result<void> GodotRenderer::set_material_scalar(const sim::AssetId asset_id, const std::string_view binding,
                                                      const float value) {
    return impl_->set_material_scalar(asset_id, binding, value);
}

void GodotRenderer::set_tread_offset(const sim::EntityId entity_id, const std::array<float, 2>& offset) {
    impl_->set_tread_offset(entity_id, offset);
}

void GodotRenderer::set_light_scale(const sim::EntityId entity_id, const std::array<float, 3>& rgb) {
    impl_->set_light_scale(entity_id, rgb);
}

core::Result<void> GodotRenderer::set_material_vector3(const sim::AssetId asset_id, const std::string_view binding,
                                                       const std::array<float, 3>& value) {
    return impl_->set_material_vector3(asset_id, binding, value);
}

core::Result<void> GodotRenderer::set_material_priority(const sim::AssetId asset_id, const std::int32_t priority) {
    return impl_->set_material_priority(asset_id, priority);
}

void GodotRenderer::set_unit_colorization(const sim::EntityId entity_id, const std::array<float, 3>& rgb) {
    impl_->set_unit_colorization(entity_id, rgb);
}

void GodotRenderer::set_unit_hologram(const sim::EntityId entity_id, const std::array<float, 3>& rgb, const float fill) {
    impl_->set_unit_hologram(entity_id, rgb, fill);
}

void GodotRenderer::clear_unit_hologram(const sim::EntityId entity_id) {
    impl_->clear_unit_hologram(entity_id);
}

void GodotRenderer::clear_unit_colorization(const sim::EntityId entity_id) {
    impl_->clear_unit_colorization(entity_id);
}

GodotRenderer::UploadedInstanceParameters GodotRenderer::uploaded_instance_parameters(const sim::EntityId entity_id) const {
    return impl_->uploaded_instance_parameters(entity_id);
}

void GodotRenderer::set_distance_fade(const sim::EntityId entity_id, const float fade) {
    impl_->set_distance_fade(entity_id, fade);
}

bool GodotRenderer::sorted_by_distance(const sim::AssetId asset_id) const {
    const auto resource = impl_->resources_.find(asset_id);
    return resource != impl_->resources_.end() && impl_->sorted_by_distance(resource->second);
}

void GodotRenderer::set_sort_place(const sim::EntityId entity_id, const std::array<float, 3>& middle, const std::uint32_t number) {
    impl_->set_sort_place(entity_id, middle, number);
}

void GodotRenderer::set_beacon_style(const sim::EntityId entity_id, const std::array<float, 3>& rgb) {
    impl_->set_beacon_style(entity_id, rgb);
}

void GodotRenderer::set_occlusion_silhouette(const sim::EntityId entity_id, const std::array<std::uint8_t, 3>& rgb,
                                             const std::uint8_t alpha) {
    impl_->set_occlusion_silhouette(entity_id, rgb, alpha);
}

void GodotRenderer::clear_occlusion_silhouette(const sim::EntityId entity_id) {
    impl_->clear_occlusion_silhouette(entity_id);
}

void GodotRenderer::show_occlusion_silhouette(const sim::EntityId entity_id, const bool shown) {
    impl_->show_occlusion_silhouette(entity_id, shown);
}

std::optional<std::uint32_t> GodotRenderer::occlusion_silhouette_of(const sim::EntityId entity_id) const {
    const auto found = impl_->silhouettes_.find(entity_id);
    if (found == impl_->silhouettes_.end()) return std::nullopt;
    return found->second;
}

std::size_t GodotRenderer::occlusion_silhouette_material_count() const { return impl_->silhouette_materials_.size(); }

void GodotRenderer::set_unit_opacity(const sim::EntityId entity_id, const float alpha) {
    impl_->set_unit_opacity(entity_id, alpha);
}

void GodotRenderer::set_object_opacity(const std::span<const sim::EntityId> parts, const float alpha) {
    impl_->set_object_opacity(parts, alpha);
}

GodotRenderer::LifecycleCounts GodotRenderer::lifecycle_counts() const noexcept {
    return impl_->lifecycle_counts();
}

std::vector<GodotRenderer::InstanceEvidence> GodotRenderer::instance_evidence() const {
    return impl_->instance_evidence();
}

std::optional<std::array<float, 12>> GodotRenderer::bone_evidence(const sim::EntityId entity, const std::int32_t bone) const {
    return impl_->bone_evidence(entity, bone);
}

void GodotRenderer::flush_instance_changes() {
    if (auto* rendering = RenderingServer::get_singleton()) impl_->batch_update(*rendering, false);
}

void GodotRenderer::set_instance_visible(const sim::EntityId entity, const bool visible) {
    impl_->set_instance_visible(entity, visible);
}

void GodotRenderer::set_camera(const FixedCamera& camera) { impl_->set_camera(camera); }

void GodotRenderer::set_lighting(const LightingState& lighting) { impl_->set_lighting(lighting); }
void GodotRenderer::set_ambient_light(const std::array<float, 3>& rgb) { impl_->set_ambient_light(rgb); }
void GodotRenderer::set_distance_fog(const std::optional<lighting::DistanceFog>& fog) { impl_->set_distance_fog(fog); }
void GodotRenderer::show_distance_fog(const bool shown) {
    scene_fogs.show(impl_.get(), shown);
    if (RenderingServer* rendering = RenderingServer::get_singleton()) write_distance_fog(*rendering);
}
lighting::FogGlobals GodotRenderer::drawn_distance_fog() noexcept { return written_distance_fog; }
void GodotRenderer::set_battle_filters(const BattleFilters& filters) { impl_->battle_filters_ = filters; }
std::size_t GodotRenderer::filtered_battle_surfaces() const {
    if (impl_->battle_filters_.empty()) return 0;
    std::size_t count = 0;
    for (const auto& [entity, instance] : impl_->instances_) {
        if (!instance.visible) continue;
        const auto resource = impl_->resources_.find(instance.asset_id);
        if (resource != impl_->resources_.end() && resource->second.battle_filtered)
            count += static_cast<std::size_t>(resource->second.surface_count);
    }
    return count;
}
void GodotRenderer::set_fog_curves(const lighting::EffectFogCurves& curves) { impl_->fog_curves_ = curves; }
lighting::FogCurve GodotRenderer::fog_curve(const std::string_view program) const { return impl_->fog_curves_.curve(program); }
core::Result<void> GodotRenderer::set_cloud_layer(const assets::Texture& texture, const lighting::EffectCloudReaders& readers) {
    return impl_->set_cloud_layer(texture, readers);
}
void GodotRenderer::set_cloud_coordinates(const lighting::CloudCoordinates& coordinates) { impl_->set_cloud_coordinates(coordinates); }
void GodotRenderer::set_water_time(const float seconds) {
    auto* rendering = RenderingServer::get_singleton();
    if (rendering == nullptr) return;
    ensure_water_globals(*rendering);
    rendering->global_shader_parameter_set(StringName("eawr_water_time"), seconds);
}
const std::optional<GodotRenderer::LightingState>& GodotRenderer::lighting() const noexcept {
    return impl_->lighting();
}

void GodotRenderer::set_wind(const WindState& wind) { impl_->set_wind(wind); }

GodotRenderer::SkyCubeCapture GodotRenderer::capture_sky_cube(
    const std::span<const sim::EntityId> sky_entities, const bool allow_partial) {
    return impl_->capture_sky_cube(sky_entities, allow_partial);
}

double GodotRenderer::sky_cube_capture_milliseconds() const { return impl_->sky_cube_capture_ms_; }

std::optional<std::array<std::array<float, 3>, 6>> GodotRenderer::sky_cube_face_means() const {
    return impl_->sky_cube_means_;
}

std::vector<std::byte> GodotRenderer::sky_cube_atlas_png() const {
    if (impl_->sky_cube_image_.is_null()) return {};
    const PackedByteArray packed = impl_->sky_cube_image_->save_png_to_buffer();
    std::vector<std::byte> bytes(static_cast<std::size_t>(packed.size()));
    if (!bytes.empty()) std::memcpy(bytes.data(), packed.ptr(), bytes.size());
    return bytes;
}

// The projection of a sky cube face camera. The viewport-aspect check allows camera_set_perspective in this file only.
void GodotRenderer::Impl::project_sky_cube_camera(const RID& camera) const {
    RenderingServer::get_singleton()->camera_set_perspective(camera, 90.0F, 0.1F, 20000.0F);
}

void GodotRenderer::set_shadows_enabled(const bool enabled) { impl_->set_shadows_enabled(enabled); }

void GodotRenderer::set_scene_bloom(const std::optional<lighting::bloom::SceneBloom>& bloom) {
    impl_->set_scene_bloom(bloom);
}

bool GodotRenderer::scene_bloom_active() const noexcept { return impl_->scene_bloom_active(); }

bool GodotRenderer::in_view(const std::array<float, 3>& centre, const float radius) const noexcept {
    return !impl_->view_cull_ || impl_->view_cull_->visible(centre, radius, {});
}

bool GodotRenderer::listing_loads(const sim::AssetId asset_id) const noexcept {
    if (impl_->residency_.active()) return true;
    const auto found = impl_->resources_.find(asset_id);
    return found != impl_->resources_.end() && found->second.stream_pending;
}

void GodotRenderer::set_casts_shadows(const sim::AssetId asset_id, const bool casts) {
    impl_->set_casts_shadows(asset_id, casts);
}

GodotRenderer::LightAxisStats GodotRenderer::light_axis_stats() const { return impl_->light_axis_stats(); }
GodotRenderer::CasterReachStats GodotRenderer::caster_reach_stats() const { return impl_->caster_reach_stats(); }
void GodotRenderer::set_object_sphere(const sim::EntityId entity_id, const std::array<float, 4>& sphere) {
    impl_->set_object_sphere(entity_id, sphere);
}
bool GodotRenderer::caster_left_out(const sim::EntityId entity_id) const {
    const auto found = impl_->instances_.find(entity_id);
    return found != impl_->instances_.end() && found->second.light_far;
}
void GodotRenderer::set_shadow_only(const sim::AssetId asset_id, const bool shadow_only) {
    impl_->set_shadow_only(asset_id, shadow_only);
}
bool GodotRenderer::set_mirror(MirrorPicture mirror) { return impl_->set_mirror(std::move(mirror)); }

void GodotRenderer::drop_mirror() {
    if (auto* rendering = RenderingServer::get_singleton()) impl_->free_mirror(*rendering);
}

void GodotRenderer::set_mirrored(const sim::EntityId entity_id) { impl_->set_mirrored(entity_id, true); }

void GodotRenderer::set_object_type(const sim::EntityId entity_id, const std::string_view type) {
    if (impl_->mirror_) impl_->set_mirrored(entity_id, impl_->mirror_->types.contains(core::to_lower(type)));
}

bool GodotRenderer::mirror_drawn() const noexcept { return impl_->mirror_drawn_; }

void GodotRenderer::set_play_uploads(const bool enabled) noexcept {
    impl_->play_uploads_ = enabled;
}

bool GodotRenderer::play_uploads() const noexcept {
    return impl_->play_uploads_;
}

void GodotRenderer::set_external_upload_backpressure(const bool enabled) {
    impl_->external_upload_backpressure_ = enabled;
    if (impl_->upload_identity_pool_) impl_->upload_identity_pool_->set_external_backpressure(enabled);
}

void GodotRenderer::wait_for_upload_space(const std::chrono::microseconds limit) {
    static_cast<void>(detail::UploadIdentityPool::wait_for_space(limit));
}

bool GodotRenderer::upload_backlogged() noexcept {
    return detail::UploadIdentityPool::any_saturated();
}

std::size_t GodotRenderer::shadow_receiving_materials() const noexcept {
    return impl_->shadow_receiving_materials();
}

std::size_t GodotRenderer::shadow_variant_failures() const noexcept {
    return impl_->shadow_variant_failures();
}

core::Result<void> GodotRenderer::enable_fog(const FogOptions& options) {
    return impl_->enable_fog(options);
}

void GodotRenderer::disable_fog() { impl_->disable_fog(); }

void GodotRenderer::set_fog_team(const std::uint32_t team) { impl_->set_fog_team(team); }

void GodotRenderer::reset_fog_stream(const std::uint64_t stream) { impl_->reset_fog_stream(stream); }

core::Result<void> GodotRenderer::declare_fog_consumer(const sim::AssetId asset_id,
    const std::optional<assets::Vec3f> land_prop_rgb) {
    return impl_->declare_fog_consumer(asset_id, land_prop_rgb);
}

core::Result<GodotRenderer::ExternalFogHandle> GodotRenderer::register_external_fog_material(
    const RID& material, const RID& shader) {
    return impl_->register_external_fog_material(material, shader);
}

void GodotRenderer::unregister_external_fog_material(const ExternalFogHandle handle) {
    impl_->unregister_external_fog_material(handle);
}

std::vector<GodotRenderer::ExternalFogEvidence> GodotRenderer::external_fog_consumers() const {
    return impl_->external_fog_evidence();
}

GodotRenderer::FogStatus GodotRenderer::fog_status() const { return impl_->fog_status(); }

std::vector<GodotRenderer::FogConsumerEvidence> GodotRenderer::fog_consumers() const {
    return impl_->fog_consumer_evidence();
}

void GodotRenderer::measure_submit(const bool enabled, const bool fine) noexcept {
    impl_->measure_submit_ = enabled;
    impl_->fine_submit_ = enabled && fine;
}
bool GodotRenderer::submit_timing_enabled() const noexcept { return impl_->measure_submit_; }
GodotRenderer::SubmitTimings GodotRenderer::submit_timings() const noexcept { return impl_->submit_timings_; }

void GodotRenderer::submit(std::shared_ptr<const sim::RenderSnapshot> snapshot) {
    impl_->arrival_textures_ = {};
    if (snapshot && impl_->stream_ && impl_->stream_->warming()) {
        if (impl_->residency_.active()) {
            impl_->stream_->release_optional_textures();
        } else {
            for (const auto& instance : snapshot->instances()) {
                if (impl_->stream_->demand(instance.asset_id)) impl_->stream_gate_.note();
            }
        }
    }
    impl_->submit(std::move(snapshot));
    if (impl_->stream_ && impl_->stream_->warming() && impl_->residency_.active())
        impl_->stream_->release_optional_textures();
}

core::Result<CaptureResult> GodotRenderer::capture(const FixedCamera& camera) {
    return impl_->capture(camera);
}

BackendInfo GodotRenderer::backend_info() const { return impl_->backend_; }
std::span<const core::Diagnostic> GodotRenderer::diagnostics() const {
    return impl_->diagnostics();
}

} // namespace eawr::presentation::godot_backend
