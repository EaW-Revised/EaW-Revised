#include "space_environment_internal.hpp"
#include "family_textures.hpp"
#include "environment_texture.hpp"
#include "galactic/planet_effect_defaults.hpp"
#include "eawr/core/load_profile.hpp"
#include "render_profile_viewport.hpp"
#include "shutdown_trace.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/particles/still_cloud.hpp"

namespace eawr::presentation::godot_backend {
namespace space_environment_detail {

core::Result<assets::Texture> prepare_environment_image(const vfs::Vfs& filesystem, const std::string_view path) {
    auto loaded = load_environment_texture(filesystem, path);
    if (!loaded) return loaded;
    return space::normalize_texture(std::move(loaded.value()));
}

std::shared_ptr<const assets::Texture> EnvironmentView::texture(const std::string& declared, std::string& logical,
                                                        std::string& failure) {
    const auto cached = textures_.find(declared);
    if (cached != textures_.end()) {
        logical = cached->second.first;
        if (!cached->second.second) failure = texture_failures_[declared];
        return cached->second.second;
    }
    std::shared_ptr<const assets::Texture> result;
    const auto path = probe_texture(*filesystem_, "data/art/textures/", declared);
    if (!path) {
        failure = "texture " + declared + " is not in the VFS";
    } else {
        logical = *path;
        auto normalized = prepare_environment_image(*filesystem_, *path);
        if (!normalized) {
            failure = core::format_diagnostic(normalized.error());
        } else {
            result = std::make_shared<const assets::Texture>(std::move(normalized.value()));
        }
    }
    textures_.emplace(declared, std::make_pair(logical, result));
    if (!result) texture_failures_[declared] = failure;
    return result;
}

bool EnvironmentView::samples_anisotropically(const std::string& effect) {
    const auto [entry, fresh] = effect_anisotropy_.try_emplace(effect, false);
    if (fresh && filesystem_ != nullptr)
        entry->second = eawr::viewer::galactic::mounted_effect_samples_anisotropically(*filesystem_, effect);
    return entry->second;
}

void EnvironmentView::upload(Item item, const space::SceneSurface& surface, const assets::Model& geometry,
                             const space::Affine& transform, const assets::Model* planned_from,
                             const bool sunlight_glow, const std::optional<std::size_t> idle) {
    const auto skip = [&](std::string cause) {
        item.cause = std::move(cause);
        items_.push_back(std::move(item));
    };
    const sim::AssetId asset = next_asset_;
    const auto matrix = instance_matrix(transform);
    const bool sky = item.role == "primary_sky" || item.role == "secondary_sky";
    // Both planet effects, whichever adapter draws them (BP-75).
    const bool planet = surface.route == space::SceneRoute::planet || assets::same_effect(surface.shader, "Planet_Deathstar.fx");
    std::optional<GodotRenderer::TranslatedPass> native;
    if (matrix && surface.native_geometry && surface.route != space::SceneRoute::missing_effect) {
        auto uploaded = renderer_->upload_shader_material(asset, geometry,
            sky ? GodotRenderer::ShaderScene::sky : planet ? GodotRenderer::ShaderScene::planet
                : GodotRenderer::ShaderScene::background);
        if (!uploaded) return skip(core::format_diagnostic(uploaded.error()));
        native = uploaded.value();
        if (native) ++next_asset_;
    }
    MaterialDescription material{
        .schema_version = MaterialDescription::current_schema_version,
        .route = MaterialRoute::modern_spatial,
        .pass = native ? native->pass : RenderPass::opaque,
        .program = {},
        .technique = {},
        .pass_name = {},
        .bindings = {},
    };
    std::vector<std::pair<std::string, std::string>> textures;
    std::vector<std::pair<std::string, std::string>> normal_maps; // GPR-04: planet only, each optional
    if (!native) {
        if (!surface.problem.empty()) return skip(surface.problem);
        switch (surface.route) {
        case space::SceneRoute::meshgloss:
            material.program = std::string(meshgloss_sky_shader);
            material.bindings = meshgloss_bindings(*surface.meshgloss, space::unlit_sky_policy());
            textures.emplace_back("BaseTexture", surface.base_texture);
            break;
        case space::SceneRoute::meshadditive:
        case space::SceneRoute::meshadditive2x:
        case space::SceneRoute::meshadditive_vcolor:
            material.pass = RenderPass::transparent;
            material.program = sky_additive::additive_sky_program(surface.route, surface.one_sided);
            material.bindings = meshadditive_bindings(*surface.meshadditive, space::meshadditive_default_inputs());
            textures.emplace_back("BaseTexture", surface.base_texture);
            break;
        case space::SceneRoute::skydome:
            bind_skydome(material, surface);
            textures.emplace_back("BaseTexture", surface.base_texture);
            if (surface.skydome) textures.emplace_back("CloudTexture", surface.skydome->cloud_texture);
            break;
        case space::SceneRoute::planet:
        case space::SceneRoute::nebula: {
            space::EnvironmentEffectInputs inputs;
            inputs.id = light_ ? "environment-0-light-0" : "no-light";
            inputs.time_seconds = 0.0F;
            inputs.light_scale = {1.0F, 1.0F, 1.0F, 1.0F};
            if (light_) {
                inputs.light_direction = space::render_from_source(light_->toward_light);
                inputs.ambient_light = light_->ambient;
                inputs.diffuse_light = light_->diffuse;
                inputs.specular_light = light_->specular;
            }
            const space::EnvironmentEffectPlan plan = space::plan_environment_effect(
                *planned_from, surface.mesh_index, surface.submesh_index, "t0", inputs);
            if (plan.status != space::EnvironmentEffectStatus::ready) {
                return skip("plan " + std::string(space::to_string(plan.status)) + ": " + plan.detail);
            }
            material = plan.material;
            textures = plan.textures;
            normal_maps = plan.normal_maps;
            if (surface.route == space::SceneRoute::planet) {
                eawr::viewer::galactic::bind_battle_planet(
                    material, eawr::viewer::galactic::mounted_planet_defaults(*filesystem_));
            }
            break;
        }
        case space::SceneRoute::legacy_mesh: {
            const auto* selector = scene::find_legacy_selector(surface.shader);
            if (!selector) return skip("companion mesh has no scene selector");
            material.route = MaterialRoute::legacy_effect;
            material.pass = selector->transparent ? RenderPass::transparent : RenderPass::opaque;
            material.program = std::string(selector->program);
            material.technique = std::string(selector->technique);
            material.pass_name = std::string(selector->pass);
            for (const auto& parameter : planned_from->meshes[surface.mesh_index].submeshes[surface.submesh_index].parameters) {
                material.bindings.push_back({parameter.name, parameter.value});
            }
            if (legacy::reads_effect_time(material)) {
                material.bindings.push_back({"eawr_effect_time", 0.0F});
            }
            if (legacy::measures_from_mesh_origin(material)) material.bindings.push_back({"eawr_mesh_origin", surface.bone_origin});
            if (selector->program == legacy::planet_deathstar::family.program)
                material.bindings.push_back({std::string(legacy::planet_deathstar::backdrop_binding), 1.0F});
            if (legacy::samples_base_texture(material)) textures.emplace_back("BaseTexture", surface.base_texture);
            for (const legacy::TextureBinding& sampled : legacy::binding_textures(material)) {
                const auto* binding = legacy::bindings::find(material, sampled.name);
                const auto* declared = binding == nullptr ? nullptr : std::get_if<std::string>(&binding->value);
                if (declared) textures.emplace_back(std::string(sampled.name), *declared);
            }
            break;
        }
        case space::SceneRoute::missing_effect: {
            const auto& selector = scene::missing_effect_selector();
            material.route = MaterialRoute::legacy_effect;
            material.program = std::string(selector.program);
            material.technique = std::string(selector.technique);
            material.pass_name = std::string(selector.pass);
            break;
        }
        case space::SceneRoute::unsupported:
            return skip(surface.problem);
        }
        const bool based = surface.route != space::SceneRoute::missing_effect && legacy::samples_base_texture(material);
        if (based && (textures.empty() || textures.front().first != "BaseTexture")) return skip("the surface binds no BaseTexture");
        // MT-09: a backdrop layer is filtered as its own mounted effect declares. A mod's planet can be a huge disc seen
        // edge-on, with the city lights on a second additive layer.
        if (material.route == MaterialRoute::modern_spatial && samples_anisotropically(surface.shader))
            eawr::viewer::galactic::request_anisotropic_sampling(material.program);
        // The authored sky is a background, even when its geometry is nearer
        // than a large placed planet. Godot uses reverse-Z: zero is the far
        // depth. Keep the sky depth test, but test it at the far plane so it
        // cannot paint over opaque scene geometry in the transparent pass.
        if (sky && material.route == MaterialRoute::modern_spatial) {
            constexpr std::string_view fragment = "void fragment() {";
            const auto offset = material.program.find(fragment);
            if (offset == std::string::npos) return skip("sky shader has no fragment function");
            material.program.insert(offset + fragment.size(), "\n    DEPTH = 0.0;");
        }
        std::shared_ptr<const assets::Texture> primary;
        if (!based) {
            primary = std::make_shared<const assets::Texture>(family_placeholder_texture(legacy::TexturePlaceholder::black));
        }
        std::vector<GodotRenderer::BindingTexture> extra;
        for (const auto& [binding, declared] : textures) {
            std::string logical;
            std::string failure;
            auto loaded = texture(declared, logical, failure);
            if (!loaded && is_skydome_cloud(surface, binding)) {
                // One missing layer never costs the whole sky: a transparent texel leaves the base layer as it is.
                not_rendered_.push_back(item.role + " " + item.object + ": Skydome.fx cloud layer: " + failure);
                loaded = std::make_shared<const assets::Texture>(family_placeholder_texture(legacy::TexturePlaceholder::black));
            }
            if (!loaded) return skip(binding + ": " + failure);
            if (binding == "BaseTexture") {
                item.texture = logical;
                primary = std::move(loaded);
            } else {
                extra.push_back({binding, {}, std::move(loaded)});
            }
        }
        if (!native && surface.route == space::SceneRoute::planet) {
            eawr::viewer::galactic::bind_planet_normals(material, normal_maps,
                [&](const std::string& binding, const std::string& declared) {
                    std::string logical;
                    std::string failure;
                    auto loaded = texture(declared, logical, failure);
                    if (!loaded) return false;
                    extra.push_back({binding, {}, std::move(loaded)});
                    return true;
                },
                [&](const std::string& binding, assets::Texture substitute) { extra.push_back({binding, std::move(substitute)}); });
        }
        material.own_program_only = true; // the translator had its try above, with what the background needs
        if (!matrix) return skip(space::placed_matrix_problem(transform).value_or("the object transform cannot be placed"));
        ++next_asset_;
        if (auto uploaded = renderer_->upload(asset, geometry, *primary, material, extra); !uploaded) {
            return skip(core::format_diagnostic(uploaded.error()));
        }
    }
    // FW-19: backdrop layers precede fading foreground geometry. Godot also
    // routes the opaque sky into its transparent pass because depth_draw_never
    // disables depth writes. Order that sky before the additive nebula layers,
    // or its later opaque colour replaces the clouds already drawn.
    // -128 is the renderer's lowest priority, so an opaque Skydome.fx sky ties with another
    // opaque sky (MeshGloss); the stock maps pair it only with the additive layers above it.
    const std::int32_t priority = material.pass == RenderPass::transparent ? -127 : -128;
    if (auto ordered = renderer_->set_material_priority(asset, priority); !ordered) {
        static_cast<void>(renderer_->release(asset));
        return skip(core::format_diagnostic(ordered.error()));
    }
    if (sunlight_glow && light_) {
        const assets::Vec3f toward = space::render_from_source(light_->toward_light);
        renderer_->set_billboard_light(asset, {toward.x, toward.y, toward.z});
    }
    // An environment surface never casts: the sky encloses the scene, and the
    // backdrop objects sit far outside any shadow the scene would use.
    renderer_->set_casts_shadows(asset, false);
    assets_.push_back(asset);
    if (!native && (surface.route == space::SceneRoute::planet || surface.route == space::SceneRoute::nebula
        || (surface.skydome && surface.skydome->scrolls())
        || legacy::reads_effect_time(material))) {
        effect_clock_assets_.push_back(asset);
    }
    instances_.push_back({static_cast<sim::EntityId>(asset), asset, *matrix});
    if (item.record) record_instances_[*item.record].push_back(instances_.size() - 1);
    renderer_->set_render_category(static_cast<sim::EntityId>(asset),
        item.role == "primary_sky" || item.role == "secondary_sky"
            ? render_categories::Role::sky : render_categories::Role::map);
    if (idle && !geometry.bones.empty() && std::any_of(geometry.meshes.begin(), geometry.meshes.end(),
            [](const assets::Mesh& mesh) {
                return mesh.bone >= 0 || std::any_of(mesh.submeshes.begin(), mesh.submeshes.end(),
                    [](const assets::Submesh& submesh) { return !submesh.skin_bones.empty(); });
            })) {
        environment_idle_[*idle].instances.emplace_back(static_cast<sim::EntityId>(asset), asset);
    }
    if (item.role == "primary_sky" || item.role == "secondary_sky" || item.role == "sun") {
        sky_instances_.emplace_back(instances_.size() - 1, transform);
    }
    item.asset = asset;
    if (native) item.route = "translated";
    item.pass = material.pass;
    item.status = "drawn";
    // A see-through surface is not in the depth the second draw compares with; an alpha-tested one is.
    const bool solid = native ? native->writes_depth && native->pass != RenderPass::transparent : material.pass == RenderPass::opaque;
    if (planet && !sky && solid) upload_background_depth_reset(item, geometry, *matrix, idle);
    items_.push_back(std::move(item));
}

void EnvironmentView::upload_background_depth_reset(const Item& body, const assets::Model& geometry,
                                                    const sim::math::Mat3x4& matrix, const std::optional<std::size_t> idle) {
    const sim::AssetId asset = next_asset_;
    MaterialDescription material{
        .schema_version = MaterialDescription::current_schema_version,
        .route = MaterialRoute::modern_spatial,
        .pass = RenderPass::transparent,
        .program = std::string(background_depth_reset_shader),
        .technique = {},
        .pass_name = {},
        .bindings = {},
        .own_program_only = true,
    };
    const auto refused = [&](const core::Diagnostic& error) {
        not_rendered_.push_back(body.role + " " + body.object + ": background depth reset: " + core::format_diagnostic(error));
    };
    ++next_asset_;
    if (auto uploaded = renderer_->upload(asset, geometry, family_placeholder_texture(legacy::TexturePlaceholder::black),
            material); !uploaded) return refused(uploaded.error());
    if (auto ordered = renderer_->set_material_priority(asset, background_depth_reset_priority); !ordered) {
        static_cast<void>(renderer_->release(asset));
        return refused(ordered.error());
    }
    renderer_->set_casts_shadows(asset, false);
    assets_.push_back(asset);
    instances_.push_back({static_cast<sim::EntityId>(asset), asset, matrix});
    if (body.record) record_instances_[*body.record].push_back(instances_.size() - 1);
    renderer_->set_render_category(static_cast<sim::EntityId>(asset), render_categories::Role::map);
    if (idle) {
        auto& group = environment_idle_[*idle].instances;
        if (std::any_of(group.begin(), group.end(), [&](const auto& entry) { return entry.second == body.asset; }))
            group.emplace_back(static_cast<sim::EntityId>(asset), asset);
    }
}

void EnvironmentView::compose_object(const Placed& placed, const std::vector<space::SceneSurface>& surfaces) {
    const bool sky = placed.role == "primary_sky" || placed.role == "secondary_sky";
    int highest_lod = -1;
    for (const auto& mesh : placed.model->meshes) highest_lod = std::max(highest_lod, scene::mesh_levels(mesh.name).lod);
    const int selected_lod = scene::selected_mesh_lod(highest_lod, options_.mesh_detail);
    for (const space::SceneSurface& surface : surfaces) {
        if (!scene::mesh_lod_selected(scene::mesh_levels(surface.mesh_name), selected_lod)) continue;
        Item item;
        item.role = placed.role;
        item.object = placed.object;
        item.record = placed.record;
        item.model = placed.model_path;
        item.mesh = surface.mesh_name;
        item.shader = surface.shader;
        item.route = std::string(space::to_string(surface.route));
        item.billboard = surface.billboard;
        const bool native = surface.native_geometry;
        if (!surface.problem.empty() && !native) {
            item.cause = surface.problem;
            items_.push_back(std::move(item));
            continue;
        }
        if (surface.billboard == 0) {
            if (placed.idle) {
                // Retain the rigid mesh's bone and local vertices for the existing
                // renderer palette; the scene surface's bind chain is already baked.
                assets::Model animated;
                animated.source = placed.model->source;
                animated.bones = placed.model->bones;
                assets::Mesh mesh = placed.model->meshes[surface.mesh_index];
                mesh.submeshes = {mesh.submeshes[surface.submesh_index]};
                animated.meshes.push_back(std::move(mesh));
                upload(std::move(item), surface, animated, placed.transform, placed.model, false, placed.idle);
            } else {
                upload(std::move(item), surface, surface.model, placed.transform, placed.model);
            }
            continue;
        }
        if (!(surface.billboard == 7 && sky)) {
            // Preserve the authored rigid bone and its local vertices. The
            // shared renderer updates its camera-facing palette every frame.
            assets::Model billboard_model;
            billboard_model.source = placed.model->source;
            billboard_model.bones = placed.model->bones;
            assets::Mesh mesh = placed.model->meshes[surface.mesh_index];
            mesh.submeshes = {mesh.submeshes[surface.submesh_index]};
            billboard_model.meshes.push_back(std::move(mesh));
            if (surface.billboard == 6) item.role = placed.role + "_glow";
            if (surface.billboard == 6 && !light_) {
                item.cause = "sunlight glow needs environment light 0";
                items_.push_back(std::move(item));
                continue;
            }
            upload(std::move(item), surface, billboard_model, placed.transform, placed.model,
                   surface.billboard == 6, placed.idle);
            continue;
        }
        space::Billboard billboard;
        if (surface.billboard == 7 && sky) {
            item.role = "sun";
            if (!light_) {
                item.cause = "environment light 0 does not decode, so the sun has no direction";
                items_.push_back(std::move(item));
                continue;
            }
            billboard = space::sun_billboard(*placed.model, surface, eye_source_, target_source_, up_source_,
                                             light_->toward_light, space::environment_sky_radius * 0.9F);
        } else {
            item.cause = "billboard mode " + std::to_string(surface.billboard) + " has no rule on a "
                + placed.role + " object";
            items_.push_back(std::move(item));
            continue;
        }
        if (!billboard.problem.empty()) {
            item.cause = billboard.problem;
            items_.push_back(std::move(item));
            continue;
        }
        upload(std::move(item), surface, billboard.model, space::identity_affine, placed.model);
    }
    if (sky) compose_sky_points(placed);
}

void EnvironmentView::compose_sky_points(const Placed& placed) {
    // The original scatters the cloud anew at every start; a fixed seed keeps captures repeatable.
    constexpr std::uint32_t cloud_seed = 12388U;
    const scene::AssetAccess access{.exists = [this](const std::string_view path) {
        return static_cast<bool>(filesystem_->stat(path)); }, .model = {}, .sha256 = {}, .particle_system = {}};
    const std::vector<scene::AttachedEffect> points = scene::model_proxy_effects(access, *placed.model);
    std::vector<animation::BonePose> bind;
    if (!points.empty()) {
        if (auto player = animation::Player::create(*placed.model))
            if (auto pose = player.value().sample({})) bind = std::move(pose.value().bones);
    }
    for (std::size_t index = 0; index < points.size(); ++index) {
        if (!placed.model->proxies[index].visible) continue;
        Item item;
        item.role = placed.role;
        item.object = placed.object;
        item.record = placed.record;
        item.model = placed.model_path;
        item.mesh = points[index].proxy_name;
        item.route = "particle_point";
        const auto skip = [&](std::string cause) {
            Item missing = item;
            missing.cause = std::move(cause);
            items_.push_back(std::move(missing));
        };
        if (points[index].resolved.empty()) {
            skip("no model or particle file of this name");
            continue;
        }
        const auto bytes = filesystem_->open(points[index].resolved);
        if (!bytes) {
            skip(core::format_diagnostic(bytes.error()));
            continue;
        }
        const auto system = particles::load_alo(bytes.value(), points[index].resolved);
        if (!system) {
            skip(core::format_diagnostic(system.error()));
            continue;
        }
        particles::EmitterFrame frame;
        if (points[index].bone < bind.size()) {
            const animation::Matrix& m = bind[points[index].bone].model_asset;
            frame.origin = {m[12], m[13], m[14]};
            frame.basis = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}};
        }
        particles::StillClouds clouds = particles::still_clouds(
            system.value(), cloud_seed + static_cast<std::uint32_t>(index), frame);
        for (std::string& cause : clouds.left_out) skip(std::move(cause));
        for (particles::StillCloud& cloud : clouds.clouds) {
            // Sprite texel times particle colour, added: what the vertex-coloured additive sky layer computes.
            space::SceneSurface surface;
            surface.mesh_name = cloud.emitter;
            surface.shader = "MeshAdditiveVColor.fx";
            surface.route = space::SceneRoute::meshadditive_vcolor;
            surface.base_texture = cloud.texture;
            surface.meshadditive = space::MeshAdditiveMaterial{
                .color = {1.0F, 1.0F, 1.0F, 1.0F}, .uv_scroll_rate = {0.0F, 0.0F, 0.0F, 0.0F}};
            cloud.geometry.source = placed.model->source;
            Item layer = item;
            layer.billboard = 0;
            layer.shader = surface.shader;
            upload(std::move(layer), surface, cloud.geometry, placed.transform, placed.model);
        }
    }
}


} // namespace space_environment_detail
} // namespace eawr::presentation::godot_backend
