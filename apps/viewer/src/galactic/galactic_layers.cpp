#include "gpu_debug_labels.hpp"
#include "galactic_mode_internal.hpp"
#include "picture_marks.hpp"
#include "render_profile_viewport.hpp"
#include "settings_store.hpp"
#include "shown_pictures.hpp"

#include "eawr/core/diagnostic.hpp"
#include "eawr/presentation/lighting/lighting.hpp"
#include "eawr/vfs/vfs.hpp"

#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/color_rect.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include <algorithm>

using namespace godot;

namespace eawr::presentation::godot_backend {
using namespace galactic_detail;

std::vector<std::pair<std::size_t, std::string>> GalacticMode::State::destroyed_models_of(
    const std::span<const std::pair<galactic_view::ObjectId, std::string>> planets) const {
    std::vector<std::pair<std::size_t, std::string>> result;
    for (const auto& [planet, path] : planets) {
        if (path.empty() || result.size() == destroyed_model_id_span) continue;
        std::pair<std::size_t, std::string> entry{planet_layer(planet), path};
        if (std::find(result.begin(), result.end(), entry) == result.end()) result.push_back(std::move(entry));
    }
    return result;
}

std::size_t GalacticMode::State::planet_layer(const galactic_view::ObjectId planet) const {
    // A preload entry of a destroyed-state model is drawn on the layer of the planets that author it.
    if (planet <= destroyed_model_id_base && destroyed_model_id_base - planet < destroyed_preloads.size())
        return destroyed_preloads[static_cast<std::size_t>(destroyed_model_id_base - planet)].first;
    if (content) {
        const auto art = content->art.find(planet);
        if (art != content->art.end()) return static_cast<std::size_t>(art->second.layer);
    }
    return 0;
}

GodotRenderer& GalacticMode::State::planet_renderer(const galactic_view::ObjectId planet) {
    const std::size_t layer = planet_layer(planet);
    return layer == 0 ? *renderer : *scenes[layer].renderer;
}

bool GalacticMode::State::build_scenes() {
    auto* canvas = memnew(CanvasLayer);
    canvas->set_name("GalacticScenes");
    galaxy_host->add_child(canvas);
    // WGP-01a: the shared render draws background, midground,
    // midforeground, then world. Independent depth buffers implement the
    // clears; the effective object flags supply the routing priority. Feed
    // each colour result under the next 3D pass: flattening additive surfaces
    // to RGBA and then alpha-compositing makes their quads occlude the backdrop.
    constexpr std::array<std::size_t, 4> composition{1, 2, 3, 0};
    Layer* previous = nullptr;
    std::vector<std::size_t> drawn_before; // the layers of the chain so far, in drawing order
    for (std::size_t index : composition) {
        Layer& layer = scenes[index];
        layer.viewport = memnew(SubViewport);
        layer.viewport->set_name(String(galactic_view::to_string(static_cast<galactic_view::SceneLayer>(index)).data()));
        layer.viewport->set_size(Vector2i(static_cast<int32_t>(camera.width), static_cast<int32_t>(camera.height)));
        layer.viewport->set_world_3d(Ref<World3D>(memnew(World3D)));
        layer.viewport->set_transparent_background(true);
        layer.viewport->set_update_mode(SubViewport::UPDATE_ALWAYS);
        // MSAA / SMAA / supersampling / anisotropy only where they smooth geometry edges: the world layer (it
        // resolves them once over the composited chain) and a middle layer the galaxy's art puts models on.
        const bool authored_models = content && std::any_of(content->art.begin(), content->art.end(),
            [index](const auto& entry) { return static_cast<std::size_t>(entry.second.layer) == index; });
        if (galactic_layer_takes_render_profile({
                .world = index == static_cast<std::size_t>(galactic_view::SceneLayer::world),
                .background = index == static_cast<std::size_t>(galactic_view::SceneLayer::background),
                .authored_models = authored_models})) {
            register_render_viewport(*layer.viewport);
            layer.takes_render_profile = true;
        }
        galaxy_host->add_child(layer.viewport);
        show_picture(*layer.viewport, *galaxy_container, *galaxy_viewport, index != 0);
        layer.host = memnew(Node3D);
        layer.viewport->add_child(layer.host);
        layer.scenario_id = layer.host->get_world_3d()->get_scenario().get_id();
        layer.image = memnew(TextureRect);
        layer.image->set_texture(layer.viewport->get_texture());
        layer.image->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
        layer.image->set_position(Vector2());
        layer.image->set_size(Vector2(static_cast<float>(camera.width), static_cast<float>(camera.height)));
        layer.image->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
        if (index == 0) renderer = std::make_unique<GodotRenderer>(*layer.host, shaders);
        else layer.renderer = std::make_unique<GodotRenderer>(*layer.host, shaders);
        if (!previous) {
            // The first pass has nothing under it: the game clears it to black, so a faded (blended) surface of this pass
            // blends over black instead of over a transparent backing.
            auto* underlay = memnew(CanvasLayer);
            underlay->set_layer(-1);
            layer.viewport->add_child(underlay);
            auto* black = memnew(ColorRect);
            black->set_color(Color(0.0F, 0.0F, 0.0F, 1.0F));
            black->set_size(Vector2(static_cast<float>(camera.width), static_cast<float>(camera.height)));
            black->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
            underlay->add_child(black);
            Ref<Environment> environment(memnew(Environment));
            environment->set_background(Environment::BG_CANVAS);
            environment->set_canvas_max_layer(-1);
            layer.host->get_world_3d()->set_environment(environment);
        }
        if (previous) {
            auto* underlay = memnew(CanvasLayer);
            underlay->set_layer(-1);
            layer.viewport->add_child(underlay);
            underlay->add_child(previous->image);
            // Forward+ linearizes the canvas background before copying it
            // into the 3D buffer. That buffer's renderer compositor expects
            // stored RGB, so encode once to cancel the canvas conversion.
            Ref<ShaderMaterial> material;
            if (RenderingServer::get_singleton()->get_rendering_device()) {
                Ref<Shader> shader(memnew(Shader));
                name_canvas_shader(*shader.ptr(), "EAWR/UI/GalacticLayerCanvasEncode");
                shader->set_code(R"GODOT(shader_type canvas_item;
void fragment() {
    vec4 colour = texture(TEXTURE, UV);
    colour.rgb = mix(1.055 * pow(max(colour.rgb, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055,
                     colour.rgb * 12.92, lessThanEqual(colour.rgb, vec3(0.0031308)));
    COLOR = colour;
}
)GODOT");
                material.instantiate();
                material->set_shader(shader);
                previous->image->set_material(material);
            }
            // #10790: the same underlay can show an earlier layer's picture instead of `previous`'s, so a layer with
            // nothing in it can be left out. apply_layer_bypass() decides which picture of an underlay is drawn. The nodes
            // stay visible: Godot records no draw for a hidden one, and drops the recorded one when it changes (#11299).
            for (std::size_t source : drawn_before) {
                if (&scenes[source] == previous) continue;
                auto* bypass = memnew(TextureRect);
                bypass->set_texture(scenes[source].viewport->get_texture());
                bypass->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
                bypass->set_position(Vector2());
                bypass->set_size(Vector2(static_cast<float>(camera.width), static_cast<float>(camera.height)));
                bypass->set_expand_mode(TextureRect::EXPAND_IGNORE_SIZE);
                if (material.is_valid()) bypass->set_material(material);
                underlay->add_child(bypass);
                layer.bypass_images[source] = bypass;
            }
            Ref<Environment> environment(memnew(Environment));
            environment->set_background(Environment::BG_CANVAS);
            environment->set_canvas_max_layer(-1);
            layer.host->get_world_3d()->set_environment(environment);
        }
        previous = &layer;
        drawn_before.push_back(index);
        GodotRenderer& target = index == 0 ? *renderer : *layer.renderer;
        if (filesystem) {
            // Let the renderer retire verified file-backed uploads before the
            // checkpoint is restored. Keep generated mip chains intact.
            target.set_model_loader([files = filesystem](const assets::Source& source) -> std::optional<assets::Model> {
                auto model = assets::load_model(*files, source.logical_path);
                if (!model) return std::nullopt;
                return std::move(model).value();
            });
            target.set_texture_loader([files = filesystem](const assets::Source& source) -> std::optional<assets::Texture> {
                if (source.authored_levels != 0) return std::nullopt;
                auto texture = assets::load_texture(*files, source.logical_path);
                if (!texture) return std::nullopt;
                return std::move(texture).value();
            });
        }
        if (content && content->light_angles) {
            GodotRenderer::LightingState state;
            state.sph = lighting::source_to_render(lighting::sph_light_all(content->lighting)).rgb;
            state.sph_fill = lighting::source_to_render(lighting::sph_light_fill(content->lighting)).rgb;
            state.ambient = {content->lighting.ambient.r * content->lighting.ambient.a, content->lighting.ambient.g * content->lighting.ambient.a, content->lighting.ambient.b * content->lighting.ambient.a};
            state.sun_diffuse = lighting::sun_diffuse(content->lighting);
            const auto direction = lighting::source_to_render(content->lighting.lights[0].direction);
            state.toward_light = {-direction.x, -direction.y, -direction.z};
            state.specular = {0.0F, 0.0F, 0.0F};
            target.set_lighting(state);
        }
    }
    canvas->add_child(scenes[0].image);
    // The window composites the retained galaxy and HUD. Capturing its image
    // needs no additional 3D camera or empty 3D post-processing pass.
    capture_renderer = std::make_unique<GodotRenderer>(*host, shaders, false);
    RenderingServer::get_singleton()->connect("frame_pre_draw",
        callable_mp_static(&State::refresh_scenes_thunk).bind(reinterpret_cast<int64_t>(this)));
    scene_refresh_connected = true;
    // Planet names use the command-bar HUD template and camera (WGP-04,
    // WGUI-05). The original map ignores Name_Adjust (WGP-203), so it is not read.
    return true;
}

void GalacticMode::State::refresh_scenes_thunk(const std::int64_t address) {
    reinterpret_cast<State*>(address)->refresh_scenes();
}

void GalacticMode::State::disconnect_scene_refresh() {
    if (!scene_refresh_connected) return;
    if (auto* server = RenderingServer::get_singleton())
        server->disconnect("frame_pre_draw",
            callable_mp_static(&State::refresh_scenes_thunk).bind(reinterpret_cast<int64_t>(this)));
    scene_refresh_connected = false;
}

void GalacticMode::State::refresh_scenes() {
    // Finalize after input, options and presentation updates. A tick alone is
    // not a change to these textures, and the live world never dirties them.
    const auto* settings = ActiveSettings::get();
    const auto video = settings ? std::optional(settings->video) : std::nullopt;
    const auto generation = render_profile_detail::apply_count();
    if (cached_video != video || cached_profile_generation != generation) {
        scene_refresh.invalidate_all();
        cached_video = video;
        cached_profile_generation = generation;
    }
    // Autonomous owners can change without a model submission. Their last
    // pixels also need clearing when a load or another teardown removes them.
    std::array<bool, 4> dynamic_owners{};
    for (std::size_t index = 1; index < scenes.size(); ++index)
        dynamic_owners[index] = bool(corruption_particles[index]) || bool(model_particles[index]);
    if (corruption_lines && content && audio_catalog)
        dynamic_owners.at(static_cast<std::size_t>(galactic_view::galactic_particle_layer(
            *audio_catalog, content->corruption_style.line_particle))) = true;
    scene_refresh.observe_dynamic_owners(dynamic_owners);
    const bool visible = !tactical && !loading && galaxy_container && galaxy_container->is_visible_in_tree()
        && galaxy_viewport && galaxy_viewport->get_update_mode() != SubViewport::UPDATE_DISABLED;
    // #10790: a middle layer with nothing in it only passes its predecessor's picture on, so the layer after it reads
    // that picture directly and the empty one is not drawn. Anything entering the layer (an instance shown, a particle
    // owner) ends the bypass in the same frame, before the draw. Only while every layer has the window's size: during a
    // staggered resize the pictures are scaled layer by layer and the chain stays whole.
    std::array<bool, 4> bypassed{};
    if (visible && options.layer_bypass) {
        const auto size = scenes[0].viewport->get_size();
        const bool aligned = std::all_of(scenes.begin(), scenes.end(), [&](const Layer& layer) { return layer.viewport->get_size() == size; });
        for (std::size_t index = 2; aligned && index < scenes.size(); ++index)
            bypassed[index] = scenes[index].submitted_instances == 0 && !dynamic_owners[index];
    }
    apply_layer_bypass(bypassed);
    if (visible) {
        std::array<bool, 4> undecoded{};
        for (std::size_t index = 1; undecoded_pictures().any() && index < scenes.size(); ++index) {
            Layer& layer = scenes[index];
            if (layer.target_id == 0) {
                layer.target_id = static_cast<std::uint64_t>(RenderingServer::get_singleton()
                    ->viewport_get_render_target(layer.viewport->get_viewport_rid()).get_id());
            }
            undecoded[index] = undecoded_pictures().contains(layer.target_id);
        }
        scene_refresh.observe_undecoded(undecoded, bypassed, Time::get_singleton()->get_ticks_msec());
    }
    const auto refresh = scene_refresh.begin_frame(visible, bypassed);
    if (!visible) return; // Loading, tactical and advanced-map owners control their disabled viewports.
    for (std::size_t index = 1; index < scenes.size(); ++index) {
        auto* viewport = scenes[index].viewport;
        viewport->set_meta("eawr_gc_bypassed", bypassed[index]);
        viewport->set_update_mode(refresh[index] ? SubViewport::UPDATE_ONCE : SubViewport::UPDATE_DISABLED);
        // These are requested refreshes, not GPU-completion counters. Retained
        // viewport timestamp queries otherwise look like fresh work every frame.
        if (refresh[index] || !viewport->has_meta("eawr_gc_refresh_requests"))
            viewport->set_meta("eawr_gc_refresh_requests", scene_refresh.requests(index));
    }
}

void GalacticMode::State::apply_layer_bypass(const std::array<bool, 4>& bypassed) {
    // The chain is 1 -> 2 -> 3 -> 0. Each layer after the first shows the picture of the nearest earlier layer that
    // is drawn: its predecessor's own image, or that layer's image kept beside it.
    // This runs just before the draw, after the nodes recorded theirs: a node shown here would draw nothing in this
    // frame and leave the window's clear colour behind the world (#11299). So only the server's item is switched.
    constexpr std::array<std::size_t, 4> composition{1, 2, 3, 0};
    auto* server = RenderingServer::get_singleton();
    for (std::size_t position = 1; position < composition.size(); ++position) {
        const std::size_t target = composition[position];
        std::size_t source = composition[position - 1];
        for (std::size_t back = position - 1; back > 0 && bypassed[composition[back]]; --back) source = composition[back - 1];
        for (std::size_t candidate = 0; candidate < position; ++candidate) {
            const std::size_t from = composition[candidate];
            auto* picture = candidate + 1 == position ? scenes[from].image : scenes[target].bypass_images[from];
            if (picture) server->canvas_item_set_visible(picture->get_canvas_item(), from == source);
        }
    }
    for (std::size_t index = 1; index < scenes.size(); ++index) {
        if (scenes[index].bypassed == bypassed[index]) continue;
        scenes[index].bypassed = bypassed[index];
        scene_refresh.invalidate(index); // Entering or leaving the bypass changes what the layers after it show.
    }
}

bool GalacticMode::State::advance_animation(const double elapsed) {
    const auto measured = measure_frame(FramePhase::animation);
    const double step = galactic_view::animation_elapsed(elapsed, paused, content && content->animate_during_pause);
    if (!service_corruption(step)) return false;
    if (step == 0.0 && animation_updates != 0) return true;
    animation_time += step;
    // AVC-05: advance each shared material once, on the same held/live clock
    // as skeletal idles. Static materials need no per-frame renderer writes.
    auto material_clock_timer = measure_frame(FramePhase::material_clock);
    for (const auto& model : models) {
        GodotRenderer& target = model.layer == 0 ? *renderer : *scenes[model.layer].renderer;
        for (const auto asset : model.effect_clock_assets) {
            if (!scenes[model.layer].visible_timed_assets.contains(asset)) continue;
            auto clock = target.set_material_scalar(asset, "eawr_effect_time", static_cast<float>(animation_time));
            if (!clock) { failure = core::format_diagnostic(clock.error()); return false; }
            scene_refresh.invalidate(model.layer);
        }
    }
    material_clock_timer.finish();
    const auto objects = render_objects();
    // Every surface upload retains the complete model skeleton and the same
    // idle clip. Sample it once per object, retaining the source bones until
    // every renderer has finished its shared-palette batch.
    std::vector<std::optional<animation::Pose>> poses(objects.size());
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const auto& planet = objects[index];
        const auto chosen = planet_models.at(planet.id);
        if (!chosen) continue;
        const auto& model = models[*chosen];
        const auto& surfaces = model.surfaces;
        const auto idle = std::find_if(surfaces.begin(), surfaces.end(),
            [](const auto& surface) { return surface.idle.has_value(); });
        const animation::Player* player = idle == surfaces.end() ? (model.proxy_player ? &*model.proxy_player : nullptr)
                                                                  : &*idle->idle;
        if (!player) continue;
        bool loop = true;
        presentation::animation::RateMod rate{};
        if (content) {
            const auto art = content->art.find(planet.id);
            if (art != content->art.end()) { loop = art->second.loop_idle; rate = art->second.idle_rate; }
        }
        // WGP-09: the cursor keeps its own restart clock. Idle_Anim_00_Rate_Mod scales the clip clock of either.
        const double clock = viewer::galactic::idle_rate_clock(
            planet.id == selection_cursor_id ? animation_time - selection_cursor.started : animation_time, rate);
        auto sample_timer = measure_frame(FramePhase::sample);
        auto pose = player->sample({static_cast<float>(clock),
            loop ? animation::PlaybackMode::loop : animation::PlaybackMode::clamp, 0.0F});
        sample_timer.finish();
        if (!pose) {
            failure = core::format_diagnostic(pose.error());
            return false;
        }
        poses[index] = std::move(pose.value());
    }
    std::array<std::vector<GalacticModelParticle>, 4> model_effects;
    for (std::size_t index = 0; index < objects.size(); ++index) {
        const auto& object = objects[index];
        const auto chosen = planet_models.at(object.id);
        if (!chosen || !poses[index]) continue;
        const auto& model = models[*chosen];
        if (model.proxies.empty()) continue;
        // On the world layer only the planets attach particles (a star cluster is a planet model of hidden meshes and
        // particle proxies); the fleet marker, cursor and station models there do not.
        const bool world = model.layer == 0;
        if (world && std::none_of(galaxy->planets.begin(), galaxy->planets.end(),
                [&](const auto& planet) { return planet.id == object.id; })) continue;
        // R-ROT-01 / WGP-02c: a planet's model space takes the same quarter turn as its surfaces, on every layer (only
        // planets reach this point: the check above for the world layer, and nothing else is drawn on the others).
        const bool turned = !fixture_enabled(GalacticHudFixture::Feature::unaligned_planets);
        const int alternate = world && object.id == seat_flight().planet() ? active_planet_alternate : 0;
        for (const auto& proxy : model.proxies) {
            if (proxy.bone >= poses[index]->bones.size() || !poses[index]->bones[proxy.bone].visible
                || !galactic_view::surface_drawn(proxy.alternate, alternate)) continue;
            const float scale = object.scale;
            const auto placed = [&](const float x, const float y, const float z) {
                return turned ? assets::Vec3f{-scale * y, scale * x, scale * z}
                              : assets::Vec3f{scale * x, scale * y, scale * z};
            };
            const auto frame_of = [&](const auto& m) {
                const assets::Vec3f offset = placed(m[12], m[13], m[14]);
                const assets::Vec3f x = placed(m[0], m[1], m[2]), y = placed(m[4], m[5], m[6]), z = placed(m[8], m[9], m[10]);
                particles::EmitterFrame result;
                result.origin = {object.position.x + offset.x, object.position.y + offset.y, object.position.z + offset.z};
                result.basis = {{x.x, x.y, x.z}, {y.x, y.y, y.z}, {z.x, z.y, z.z}};
                return result;
            };
            const particles::EmitterFrame frame = frame_of(poses[index]->bones[proxy.bone].model_asset);
            model_effects[model.layer].push_back({object.id, proxy.ordinal, model.logical_path, proxy.effect, frame});
            if (proxy.mesh && proxy.mesh->owner_bone < poses[index]->bones.size()) {
                const auto owner = frame_of(poses[index]->bones[proxy.mesh->owner_bone].model_asset);
                model_effects[model.layer].back().mesh = &*proxy.mesh;
                model_effects[model.layer].back().mesh_frame = {owner.origin, owner.basis};
            }
        }
    }
    for (std::size_t layer = 0; layer < scenes.size(); ++layer) {
        auto& owner = model_particles[layer];
        if (!owner && !model_effects[layer].empty() && scenes[layer].host && filesystem)
            owner = std::make_unique<CorruptionParticles>(*scenes[layer].host, filesystem);
        if (owner && !owner->service_model_particles(model_effects[layer], layer != 0, camera, step, failure)) return false;
    }
    for (std::size_t index = 0; index < scenes.size(); ++index)
        (index == 0 ? *renderer : *scenes[index].renderer).begin_skin_batch(false);
    struct FinishBatches final {
        State& state;
        ~FinishBatches() {
            for (std::size_t index = 0; index < state.scenes.size(); ++index)
                static_cast<void>((index == 0 ? *state.renderer : *state.scenes[index].renderer).end_skin_batch());
        }
    } finish{*this};
    for (std::size_t index = 0; index < objects.size(); ++index) {
        if (!poses[index]) continue;
        const auto& planet = objects[index];
        for (const auto& surface : models[*planet_models.at(planet.id)].surfaces) {
            if (!surface.idle) continue;
            // Instance identities are established by refresh_model_instances,
            // including retained hidden zoom alternatives. Never scan another
            // object's pieces to find this object's surface.
            const auto bind_timer = measure_frame(FramePhase::bind);
            const auto piece = piece_entities.find({planet.id, surface.asset});
            if (piece == piece_entities.end() || hidden_pieces.contains(piece->second)) continue;
            auto applied = planet_renderer(planet.id).set_skin_pose(piece->second, surface.asset, poses[index]->bones);
            if (!applied) {
                failure = core::format_diagnostic(applied.error());
                return false;
            }
            scene_refresh.invalidate(planet_layer(planet.id));
        }
    }
    for (std::size_t index = 0; index < objects.size(); ++index) {
        if (!poses[index]) continue;
        idle_poses.insert_or_assign(objects[index].id,
            IdlePose{*planet_models.at(objects[index].id), std::move(poses[index]->bones)});
    }
    ++animation_updates;
    return true;
}

bool GalacticMode::State::pose_from_sample(const galactic_view::ObjectId object, const sim::EntityId entity,
    const sim::AssetId asset) {
    const auto pose = idle_poses.find(object);
    const auto chosen = planet_models.find(object);
    // No sample yet, or one of the model the object wore before: the next advance_animation() poses it.
    if (pose == idle_poses.end() || chosen == planet_models.end() || chosen->second != pose->second.model) return true;
    for (const auto& surface : models[pose->second.model].surfaces) {
        if (surface.asset != asset || !surface.idle) continue;
        auto applied = planet_renderer(object).set_skin_pose(entity, surface.asset, pose->second.bones);
        if (!applied) {
            failure = core::format_diagnostic(applied.error());
            return false;
        }
        break;
    }
    return true;
}

} // namespace eawr::presentation::godot_backend
