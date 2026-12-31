#include "space_populate.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/presentation/space/space.hpp"
#include "frame_timer.hpp"
#include "menu_timeline.hpp"
#include "render_profile_viewport.hpp"

#include "family_textures.hpp"
#include "missing_texture.hpp"
#include "galactic/planet_effect_defaults.hpp"
#include "space_populate_internal.hpp"
#include "surface_bind_poses.hpp"
#include "compose_texture_cache.hpp"
#include "shield_shell.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/animation/animation.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/presentation/ui/pads.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

namespace eawr::presentation::godot_backend {

namespace {
// --eawr-space-populate-reject-upload-model: the model path contains the fragment, ignoring case.
[[nodiscard]] bool test_rejects_model(const std::string_view fragment, const std::string_view model_path) {
    if (fragment.empty() || fragment.size() > model_path.size()) return false;
    const auto lower = [](const char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    for (std::size_t start = 0; start + fragment.size() <= model_path.size(); ++start) {
        std::size_t at = 0;
        while (at < fragment.size() && lower(model_path[start + at]) == lower(fragment[at])) ++at;
        if (at == fragment.size()) return true;
    }
    return false;
}
} // namespace

// The land path's lighting policy (MapMode::State::lighting_state) applied to
// the space scene: SH from the environment's three lights and ambient, or the
// frozen P0 hemisphere constants.
[[nodiscard]] GodotRenderer::LightingState space_populate_detail::lighting_state(const SpacePopulation::Options& options,
                                                          const float max_distance) {
    auto state = space_shadow_settings(active_render_profile(), max_distance);
    state.shadows = options.shadows;
    state.shadow_floor = {options.environment.shadow.r, options.environment.shadow.g, options.environment.shadow.b};
    lighting::IrradianceMatrices matrices;
    lighting::IrradianceMatrices fill;
    lighting::Vec3 toward{};
    if (options.policy == lighting::Policy::sh) {
        matrices = lighting::source_to_render(lighting::sph_light_all(options.environment));
        fill = lighting::source_to_render(lighting::sph_light_fill(options.environment));
        state.ambient = {options.environment.ambient.r * options.environment.ambient.a, options.environment.ambient.g * options.environment.ambient.a, options.environment.ambient.b * options.environment.ambient.a};
        state.sun_diffuse = lighting::sun_diffuse(options.environment);
        const lighting::Vec3 sun = options.environment.lights[0].direction;
        toward = lighting::source_to_render(lighting::Vec3{-sun.x, -sun.y, -sun.z});
        state.specular = lighting::sun_specular(options.environment);
    } else {
        matrices = lighting::hemisphere_matrices();
        fill = lighting::hemisphere_fill_matrices();
        state.sun_diffuse = lighting::hemisphere_directional;
        const auto& raw = lighting::hemisphere_light_direction;
        toward = {raw[0], raw[1], raw[2]};
        state.specular = {2.0F, 1.88F, 1.72F};
    }
    const float length = std::sqrt(toward.x * toward.x + toward.y * toward.y + toward.z * toward.z);
    state.toward_light = {toward.x / length, toward.y / length, toward.z / length};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        state.sph[channel] = matrices.rgb[channel];
        state.sph_fill[channel] = fill.rgb[channel];
    }
    return state;
}


std::optional<SpacePopulation::SurfaceUpload> SpacePopulation::upload_surface(
    GodotRenderer& renderer, const vfs::Vfs& filesystem, scene::VfsAssetCache& cache,
    ComposeTextureCache& textures, SurfaceBindPoses& poses, sim::AssetId& next_asset,
    const std::string_view model_path, const std::uint32_t mesh_index, const std::uint32_t submesh_index,
    const scene::LegacySelector& selector, const std::string& texture_path,
    const std::optional<std::array<std::uint8_t, 3>>& colour, const std::string& identity) {
        const auto loaded = cache.shared_model(model_path);
        if (!loaded) {
            reject_upload(identity + ": " + core::format_diagnostic(loaded.error()));
            return std::nullopt;
        }
        const auto& model = *loaded.value();
        if (MenuTimeline::enabled()) {
            MenuTimeline::detail_add("surface " + std::string(model_path) + " mesh " + std::to_string(mesh_index)
                                     + " submesh " + std::to_string(submesh_index) + " texture " + texture_path);
        }
        const assets::Mesh& source_mesh = model.meshes[mesh_index];
        // BP-74: phase-gated meshes must be drawable when their live phase selects them.
        const bool force_visible = ieq(source_mesh.name, "buildup") || ieq(source_mesh.name, "charged");
        const assets::Submesh& submesh = source_mesh.submeshes[submesh_index];
        const bool effect_missing = selector.program == scene::missing_effect_selector().program;
        std::optional<core::load_profile::Scope> profile;  // one phase at a time through this function
        profile.emplace(core::load_profile::Phase::surface_texture_base);
        // Share the immutable pixels with the upload, restore recipe and identity job.
        std::shared_ptr<const assets::Texture> texture;
        if (!effect_missing && !texture_path.empty()) {
            // #5989: a single-level hull texture of an opaque ship material gets its mip chain from the texture read-ahead.
            const scene::TextureProcessing processing = space_base_processing_for(selector);
            texture = textures.get(textures.adapter_key(texture_path, processing), [&]() -> std::optional<assets::Texture> {
                auto decoded = textures.decode(filesystem, texture_path, processing);
                return decoded ? std::move(decoded.value()) : report_missing_texture(texture_path);
            });
        }
        if (!texture && !effect_missing) for (const assets::MaterialParameter& parameter : submesh.parameters) {
            const auto* name = std::get_if<std::string>(&parameter.value);
            if (name && !name->empty() && ieq(parameter.name, "BaseTexture"))
                texture = std::make_shared<const assets::Texture>(report_missing_texture(*name));
        }
        if (!texture) texture = std::make_shared<const assets::Texture>(untextured_texel());
        profile.emplace(core::load_profile::Phase::surface_material_build);
        MaterialDescription material{
            .schema_version = MaterialDescription::current_schema_version,
            .route = MaterialRoute::legacy_effect,
            .pass = selector.transparent ? RenderPass::transparent : RenderPass::opaque,
            .program = std::string(selector.program),
            .technique = std::string(selector.technique),
            .pass_name = std::string(selector.pass),
            .bindings = {},
        };
        if (!effect_missing) for (const assets::MaterialParameter& parameter : submesh.parameters) {
            material.bindings.push_back({parameter.name, parameter.value});
        }
        if (legacy::reads_effect_time(material)) {
            material.bindings.push_back({"eawr_effect_time", 0.0F});
        }
        if (colour && !effect_missing && scene::colorizes(submesh.shader)) {
            std::erase_if(material.bindings, [](const MaterialBinding& binding) { return ieq(binding.name, "Colorization"); });
            material.bindings.push_back({"Colorization", scene::colorization_binding(material.program, *colour)});
        }
        profile.emplace(core::load_profile::Phase::surface_texture_bindings);
        // #5989, #6725: the declared textures of the family's sampled bindings with the chain each gets: the normal chain
        // for the flat-normal bindings, the plain chain for gloss, specular, wave, distortion and cloud textures.
        std::vector<std::pair<std::string, scene::TextureProcessing>> binding_chains;
        if (!effect_missing) {
            for (const SampledBinding& slot : sampled_bindings(selector)) {
                const MaterialBinding* binding = legacy::bindings::find(material, slot.name);
                if (const auto* declared = binding == nullptr ? nullptr : std::get_if<std::string>(&binding->value))
                    binding_chains.emplace_back(*declared, binding_processing_for(slot.normal));
            }
        }
        const std::vector<GodotRenderer::BindingTexture> family_textures = family_binding_textures(material,
            [&](const std::string_view declared) -> std::shared_ptr<const assets::Texture> {
                const std::string path = probe(cache, "data/art/textures/", declared, texture_suffixes);
                if (path.empty()) return {};
                if (MenuTimeline::enabled()) MenuTimeline::detail_add("family texture " + path);
                scene::TextureProcessing processing = scene::TextureProcessing::none;
                for (const auto& [name, chain] : binding_chains) {
                    if (name == declared) { processing = chain; break; }
                }
                return textures.get(textures.adapter_key(path, processing), [&]() -> std::optional<assets::Texture> {
                    auto decoded = textures.decode(filesystem, path, processing);
                    if (!decoded) return std::nullopt;
                    return std::move(decoded.value());
                });
            });
        profile.emplace(core::load_profile::Phase::surface_renderer_upload);
        std::optional<core::load_profile::DetailModelScope> upload_timer;
        upload_timer.emplace(model_path, core::load_profile::ModelField::upload);
        renderer.stream_uploads(true);
        const auto uploaded = (options_.reject_upload_for_test && upload_failures_.empty())
                || test_rejects_model(options_.reject_upload_model_for_test, model_path)
            ? core::Result<void>::failure({.code = "EAWR-SPACE-POPULATE-TEST",
                                           .message = "injected supported surface upload failure", .logical_path = {}, .line = {}, .column = {}, .source_id = {}})
            : renderer.upload_cached(next_asset,
                ModelUpload{loaded.value(),
                    ModelSurface{mesh_index, submesh_index, force_visible}},
                texture, material, family_textures, textures.for_mount(filesystem));
        renderer.stream_uploads(false);
        upload_timer.reset();
        if (!uploaded) {
            reject_upload(identity + " shader " + submesh.shader + ": "
                                       + core::format_diagnostic(uploaded.error()));
            return std::nullopt;
        }
        profile.reset();
        const sim::AssetId asset = next_asset++;
        if (!scene::model_casts_shadow(model)) renderer.set_casts_shadows(asset, false);
        const bool translated = renderer.translated_asset(asset);
        return register_surface_upload(asset, loaded.value(), mesh_index, submesh_index,
            translated ? RenderPass::opaque : material.pass, !translated && legacy::reads_effect_time(material), &poses);
    }

// #8799: the report keeps the refusal; godot.log names the asset (identity) and the renderer's diagnostic.
void SpacePopulation::reject_upload(std::string detail) {
    if (const auto line = undrawn_log_.note_upload_rejection(detail))
        godot::UtilityFunctions::print(godot::String::utf8(line->c_str()));
    upload_failures_.push_back(std::move(detail));
}

SpacePopulation::SurfaceUpload SpacePopulation::measure_surface(
    const std::shared_ptr<const assets::Model>& owner, const std::uint32_t mesh_index,
    const std::uint32_t submesh_index, SurfaceBindPoses* poses) {
        const auto& model = *owner;
        const assets::Submesh& submesh = model.meshes[mesh_index].submeshes[submesh_index];
        std::optional<core::load_profile::Scope> profile;
        SurfaceUpload upload;
        profile.emplace(core::load_profile::Phase::surface_pose_bounds);
        const std::int32_t bone = model.meshes[mesh_index].bone;
        if (!model.bones.empty() && (bone >= 0 || !submesh.skin_bones.empty())) {
            // Draw the bind pose until this placement's idle clip is sampled.
            upload.pose = poses ? poses->get(owner) : SurfaceBindPoses::sample(model);
        }
        for (const assets::Vertex& vertex : submesh.vertices) {
            std::array<float, 3> point{vertex.position.x, vertex.position.y, vertex.position.z};
            if (upload.pose && bone >= 0 && static_cast<std::size_t>(bone) < upload.pose->size()) {
                const animation::BonePose& posed = (*upload.pose)[static_cast<std::size_t>(bone)];
                const animation::Matrix& m = submesh.skin_bones.empty() ? posed.model_asset : posed.skin_asset;
                point = {m[0] * point[0] + m[4] * point[1] + m[8] * point[2] + m[12],
                         m[1] * point[0] + m[5] * point[1] + m[9] * point[2] + m[13],
                         m[2] * point[0] + m[6] * point[1] + m[10] * point[2] + m[14]};
            }
            for (std::size_t axis = 0; axis < 3; ++axis) {
                upload.minimum[axis] = std::min(upload.minimum[axis], point[axis]);
                upload.maximum[axis] = std::max(upload.maximum[axis], point[axis]);
            }
        }
        return upload;
    }

SpacePopulation::SurfaceUpload SpacePopulation::register_surface_upload(const sim::AssetId asset,
    const std::shared_ptr<const assets::Model>& model, const std::uint32_t mesh_index,
    const std::uint32_t submesh_index, const RenderPass pass, const bool effect_clock, SurfaceBindPoses* poses) {
        SurfaceUpload upload = measure_surface(model, mesh_index, submesh_index, poses);
        upload.renderer_asset = asset;
        uploaded_.push_back(upload.renderer_asset);
        if (effect_clock) effect_clock_assets_.push_back(upload.renderer_asset);
        passes_.emplace(upload.renderer_asset, pass);
        ++surfaces_uploaded_;
        return upload;
    }


std::optional<SpacePopulation::SurfaceUpload> SpacePopulation::upload_planet_surface(
    GodotRenderer& renderer, const vfs::Vfs& filesystem, scene::VfsAssetCache& cache,
    ComposeTextureCache& textures, sim::AssetId& next_asset,
    const std::string_view model_path, const std::uint32_t mesh_index, const std::uint32_t submesh_index,
    const std::span<const scene::TextureBinding> resolved, const std::string& identity, std::string& skipped) {
        const auto loaded = cache.shared_model(model_path);
        if (!loaded) {
            reject_upload(identity + ": " + core::format_diagnostic(loaded.error()));
            return std::nullopt;
        }
        const assets::Model& model = *loaded.value();
        std::optional<core::load_profile::Scope> profile;
        profile.emplace(core::load_profile::Phase::surface_material_build);
        // The scene light of the legacy hull materials (the same state the renderer is given) feeds the planner. The
        // effect clock stays unread: the t0 fallback samples no scrolling cloud.
        const GodotRenderer::LightingState light = !options_.sets_light && renderer.lighting()
            ? *renderer.lighting() : space_populate_detail::lighting_state(options_, 0.0F);
        space::EnvironmentEffectInputs inputs;
        inputs.id = "space-battle-light-0";
        inputs.time_seconds = 0.0F;
        inputs.light_scale = {1.0F, 1.0F, 1.0F, 1.0F};
        inputs.light_direction = {light.toward_light[0], light.toward_light[1], light.toward_light[2]};
        inputs.ambient_light = {light.ambient[0], light.ambient[1], light.ambient[2]};
        inputs.diffuse_light = {light.sun_diffuse[0], light.sun_diffuse[1], light.sun_diffuse[2]};
        inputs.specular_light = {light.specular[0], light.specular[1], light.specular[2]};
        space::EnvironmentEffectPlan plan =
            space::plan_environment_effect(model, mesh_index, submesh_index, "t0", inputs);
        if (plan.status != space::EnvironmentEffectStatus::ready) {
            skipped = "plan " + std::string(space::to_string(plan.status)) + ": " + plan.detail;
            return std::nullopt;
        }
        eawr::viewer::galactic::bind_battle_planet(plan.material, eawr::viewer::galactic::mounted_planet_defaults(filesystem));
        profile.emplace(core::load_profile::Phase::surface_texture_planet);
        // Every environment texture takes the plain colour chain (the backdrop and galaxy planets do too).
        std::shared_ptr<const assets::Texture> primary;
        std::vector<GodotRenderer::BindingTexture> extra;
        for (const auto& [binding, declared] : plan.textures) {
            // The scene builder already resolved every texture the surface names (its reference probe).
            std::string path;
            for (const scene::TextureBinding& named : resolved)
                if (ieq(named.parameter, binding)) path = named.resolved;
            if (path.empty()) {
                skipped = binding + " " + declared + " is not in the VFS";
                return std::nullopt;
            }
            if (MenuTimeline::enabled()) MenuTimeline::detail_add("planet texture " + path);
            const auto held = textures.get(textures.adapter_key(path, scene::TextureProcessing::colour_mip_chain),
                [&]() -> std::optional<assets::Texture> {
                    auto decoded = textures.decode(filesystem, path, scene::TextureProcessing::colour_mip_chain);
                    if (!decoded) return std::nullopt;
                    return std::move(decoded.value());
                });
            if (!held) {
                skipped = binding + " " + path + " did not decode";
                return std::nullopt;
            }
            if (ieq(binding, "BaseTexture")) primary = held;
            else extra.push_back({binding, {}, held});
        }
        if (!primary) {
            skipped = "the surface binds no BaseTexture";
            return std::nullopt;
        }
        eawr::viewer::galactic::bind_planet_normals(plan.material, plan.normal_maps,
            [&](const std::string& binding, const std::string&) {
                std::string path;
                for (const scene::TextureBinding& named : resolved)
                    if (ieq(named.parameter, binding)) path = named.resolved;
                if (path.empty()) return false;
                const auto held = textures.get(textures.adapter_key(path, scene::TextureProcessing::colour_mip_chain),
                    [&]() -> std::optional<assets::Texture> {
                        auto decoded = textures.decode(filesystem, path, scene::TextureProcessing::colour_mip_chain);
                        if (!decoded) return std::nullopt;
                        return std::move(decoded.value());
                    });
                if (!held) return false;
                extra.push_back({binding, {}, held});
                return true;
            },
            [&](const std::string& binding, assets::Texture substitute) { extra.push_back({binding, std::move(substitute)}); });
        profile.emplace(core::load_profile::Phase::surface_renderer_upload);
        const auto uploaded = renderer.upload_cached(next_asset,
            ModelUpload{loaded.value(), ModelSurface{mesh_index, submesh_index, false}}, primary, plan.material, extra,
            textures.for_mount(filesystem));
        if (!uploaded) {
            reject_upload(identity + " shader Planet.fx: " + core::format_diagnostic(uploaded.error()));
            return std::nullopt;
        }
        profile.reset();
        const sim::AssetId asset = next_asset++;
        if (!scene::model_casts_shadow(model)) renderer.set_casts_shadows(asset, false);
        // GPR-05: the planet's clouds run on the effect clock.
        return register_surface_upload(asset, loaded.value(), mesh_index, submesh_index, plan.material.pass, true);
    }

std::optional<SpacePopulation::SurfaceUpload> SpacePopulation::upload_shell(
    GodotRenderer& renderer, const vfs::Vfs& filesystem, scene::VfsAssetCache& cache,
    ComposeTextureCache& textures, sim::AssetId& next_asset, const std::string_view model_path, const std::uint32_t mesh_index,
    const std::uint32_t submesh_index, std::string& status, const bool neutral_distortion,
    const std::optional<std::array<float, 4>>& colour) {
        const auto loaded = cache.shared_model(model_path);
        if (!loaded) {
            status = "model decode failed: " + core::format_diagnostic(loaded.error());
            return std::nullopt;
        }
        const auto& model = *loaded.value();
        const assets::Submesh& submesh = model.meshes[mesh_index].submeshes[submesh_index];
        const bool effect_missing = scene::missing_material_effect(cache.access(), submesh.shader);
        const bool texture_free = effect_missing
            || shield_name_equal(submesh.shader, legacy::mesh_shield::farseer_family.program);
        MaterialDescription material = meshshield_material(submesh, neutral_distortion, effect_missing);
        if (colour && !texture_free) tint_shield(material, *colour);
        std::shared_ptr<const assets::Texture> base;
        std::vector<GodotRenderer::BindingTexture> extra;
        if (texture_free) base = std::make_shared<const assets::Texture>(untextured_texel());
        if (!texture_free) for (const std::string_view binding : {std::string_view("BaseTexture"), std::string_view("WaveTexture"),
                                               std::string_view("DistortionTexture")}) {
            const MaterialBinding* found = nullptr;
            for (const MaterialBinding& entry : material.bindings) {
                if (ieq(entry.name, binding)) found = &entry;
            }
            const auto* name = found == nullptr ? nullptr : std::get_if<std::string>(&found->value);
            const std::string path = name == nullptr ? std::string{}
                                                     : probe(cache, "data/art/textures/", *name, texture_suffixes);
            if (path.empty() && neutral_distortion && binding == "DistortionTexture") {
                // WST-12: the stock cloak names a distortion texture the FoC data does not ship. A
                // black texel offsets nothing (the shader adds 0.25 x its rg); what FoC binds for a
                // missing texture is unverified.
                assets::Texture neutral;
                neutral.width = 1;
                neutral.height = 1;
                neutral.mips.push_back({1, 1, 4, std::vector<std::byte>{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{255}}});
                extra.push_back({std::string(binding), std::move(neutral)});
                status = "composed; " + std::string(binding) + " " + (name == nullptr ? std::string("missing") : *name + " unresolved")
                    + ": no distortion";
                continue;
            }
            if (path.empty()) {
                status = std::string(binding) + " " + (name == nullptr ? std::string("missing") : *name + " unresolved");
                return std::nullopt;
            }
            // #6725: the shell's three textures get the plain chain from the initial compose's read-ahead (its loader
            // builds it for a texture nobody offered); a shell composed during the battle has no read-ahead and keeps the
            // texture as decoded. Most ship types name the same three textures: held like a hull's, not decoded per type.
            std::string failure;
            auto held = textures.get(textures.adapter_key(path, scene::TextureProcessing::colour_mip_chain),
                [&]() -> std::optional<assets::Texture> {
                    auto decoded = textures.decode(filesystem, path, scene::TextureProcessing::colour_mip_chain);
                    if (decoded) return std::move(decoded.value());
                    failure = core::format_diagnostic(decoded.error());
                    return std::nullopt;
                });
            if (!held) {
                status = std::string(binding) + " " + path + ": " + failure;
                return std::nullopt;
            }
            if (binding == "BaseTexture") base = std::move(held);
            else extra.push_back({std::string(binding), {}, std::move(held)});
        }
        renderer.stream_uploads(true);
        const auto uploaded = renderer.upload_cached(next_asset,
            ModelUpload{loaded.value(),
                ModelSurface{mesh_index, submesh_index, true}}, base, material, extra, textures.for_mount(filesystem));
        renderer.stream_uploads(false);
        if (!uploaded) {
            status = "upload_failed: " + core::format_diagnostic(uploaded.error());
            return std::nullopt;
        }
        // BP-23: only a shadow mesh casts, and a shell has none. A mod's shell effect may be of a kind that would.
        renderer.set_casts_shadows(next_asset, false);
        SurfaceUpload upload;
        upload.renderer_asset = next_asset++;
        uploaded_.push_back(upload.renderer_asset);
        passes_.emplace(upload.renderer_asset, material.pass);
        if (!texture_free) shield_assets_.push_back(upload.renderer_asset);
        const std::int32_t bone = model.meshes[mesh_index].bone;
        if (!model.bones.empty() && (bone >= 0 || !submesh.skin_bones.empty())) {
            upload.pose = SurfaceBindPoses::sample(model);
        }
        return upload;  // no bounds: the shell is not part of the pick box
    }

} // namespace eawr::presentation::godot_backend
