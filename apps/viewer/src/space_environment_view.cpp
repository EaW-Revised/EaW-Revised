#include "eawr/scene/scene.hpp"
#include "eawr/assets/effect_name.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "eawr/data/tag_trace.hpp"
#include "space_environment_internal.hpp"
#include "eawr/presentation/space/frame_instances.hpp"
#include "space_removed_records.hpp"
#include "environment_texture.hpp"
#include "shader_activation_owner.hpp"
#include "startup_trace.hpp"
#include "menu_timeline.hpp"
#include "settings_store.hpp"
#include "viewer_light_scale.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/texture_digest.hpp"

#include <algorithm>
#include <cmath>
#include <cassert>
#include <cstring>
#include <fstream>
#include <future>
#include "eawr/core/load_profile.hpp"
#include "render_profile_viewport.hpp"
#include "shutdown_trace.hpp"
#include "viewer_log_path.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"

namespace eawr::presentation::godot_backend {
namespace {

// ---------------------------------------------------------------------------
// E-space-environment-v1: the default space map view (P1 #27, rescope
// 2026-09-24). Everything below is judged by eye; the pure rules live in
// space/environment_scene.hpp.
// ---------------------------------------------------------------------------

constexpr std::string_view effect_clock_rule =
    "retail scene clock: TIME gains LogicalFPS / 1000 = 0.03 s per 30 Hz sim frame and wraps at 28800 s; here "
    "per admitted tactical frame (FD-74); standalone scenes use real time live or held capture ticks, plus "
    "--eawr-map-idle-offset). Nebula.fx moves only through it: vertex wave and UV scroll";

[[nodiscard]] TacticalLoad load_space_tactical(const vfs::Vfs& filesystem) {
    TacticalLoad result;
    constexpr std::string_view tactical_path = "data/xml/tacticalcameras.xml";
    constexpr std::string_view constants_path = "data/xml/gameconstants.xml";
    auto tactical_bytes = filesystem.open(tactical_path);
    auto constants_bytes = filesystem.open(constants_path);
    if (!tactical_bytes || !constants_bytes) {
        result.failure = core::format_diagnostic(!tactical_bytes ? tactical_bytes.error() : constants_bytes.error());
        return result;
    }
    const std::string tactical_sha = hash_bytes(tactical_bytes.value());
    const std::string constants_sha = hash_bytes(constants_bytes.value());
    auto loaded = presentation::camera::load_constants({tactical_bytes.value(), tactical_path, tactical_sha},
        {constants_bytes.value(), constants_path, constants_sha}, presentation::camera::Mode::space);
    if (!loaded) {
        result.failure = core::format_diagnostic(loaded.error());
        return result;
    }
    const presentation::camera::Constants& constants = loaded.value().constants;
    result.constants = constants;
    // The movie and free-flight views use the mounted Unlocked definition, independent of Space_Mode.
    if (const auto unlocked = tactical::load_constants({tactical_bytes.value(), tactical_path, tactical_sha},
            {constants_bytes.value(), constants_path, constants_sha}, tactical::Mode::unlocked))
        result.fade = viewer::SpaceCameraFade(unlocked.value().constants);
    result.values.distance = constants.distance_default;
    result.values.pitch_degrees = constants.pitch_default;
    result.values.fov_degrees = constants.fov_default;
    result.values.near_plane = constants.near_clip;
    result.values.yaw_degrees = constants.yaw_default;
    result.source = "Space_Mode, data/xml/tacticalcameras.xml sha256 " + tactical_sha;
    return result;
}

// The presentation side of the saved camera's stored binary32 values (skirmish::AttractCamera).
[[nodiscard]] float float_of(const std::uint32_t bits) noexcept {
    float value{};
    static_assert(sizeof value == sizeof bits);
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

} // namespace

namespace space_environment_detail {

// What the attract load's environment steps share: the sky models, the scene cache and the built placements.
struct ReadyScratch final {
    std::map<std::string, assets::Model> sky_models;
    std::unique_ptr<scene::VfsAssetCache> cache;
    scene::Scene built;
    // The placements' models decoded ahead on a reader thread (the steps ask the store in placement order); joined with
    // the rest of the scratch.
    std::unique_ptr<scene::ModelPrefetch> models;
    // At most one sky image is prepared at a time. Only the continuation
    // knows about the renderer and the placed model owned by sky_models.
    bool prepare_sky_image{};
    std::function<void(std::shared_ptr<const assets::Texture>)> draw_sky;
    std::future<std::shared_ptr<const assets::Texture>> sky_image;
    // Destroy the future first. On cancellation LoadJob drops its callbacks (and
    // joins this task) before releasing the map and its mounted content.
    std::future<scene::Scene> background;

    scene::BuildInput scene_input(const assets::Map& map, const vfs::Vfs& filesystem,
                                  const SpaceEnvironment::Options& options) {
        cache = std::make_unique<scene::VfsAssetCache>(filesystem);
        scene::BuildInput input;
        input.map = &map;
        input.map_sha256 = options.map_sha256;
        input.catalog = options.catalog;
        input.access = cache->access();
        return input;
    }
};

bool EnvironmentView::ready(Node3D& host, const assets::Map& map, const vfs::Vfs& filesystem,
                            const assets::ObjectTypeCatalog& catalog, const bool catalog_loaded,
                            const std::string& catalog_failure, const EnqueueLoadStep& enqueue) {
    if (enqueue) {
        // The same pieces prepare_ready runs back to back, one load step each, in the same order.
        const auto scratch = std::make_shared<ReadyScratch>();
        const auto timed = [](auto&& body) {
            core::load_profile::Scope scope(core::load_profile::Phase::scene_environment);
            return body();
        };
        enqueue([this, timed, node = &host, source = &map, fs = &filesystem, catalog_failure] {
            MenuTimeline::detail("background head: cameras");
            return timed([&] { return prepare_head(*node, *source, *fs, catalog_failure); });
        });
        enqueue([this, timed, node = &host, fs = &filesystem] {
            MenuTimeline::detail("background renderer");
            timed([&] { prepare_renderer(*node, *fs); return true; });
            // The staged load holds its next step while the identity pool is backed up (LoadJob gate in MapMode) instead of
            // waiting for the pool inside an upload.
            if (renderer_) renderer_->set_external_upload_backpressure(true);
            return true;
        });
        const bool overlap = options_.overlap_attract_scene && options_.model_prefetch_solid_state
            && options_.catalog != nullptr && !data::tag_trace::enabled();
        scratch->prepare_sky_image = overlap;
        if (overlap) {
            enqueue([this, scratch, source = &map, fs = &filesystem] {
                // Only the data build uses this cache wrapper. The sky has its own.
                // Keep all material decisions and renderer calls on the load thread.
                auto input = scratch->scene_input(*source, *fs, options_);
                try {
                    scratch->background = std::async(std::launch::async,
                        [input = std::move(input)] { return scene::build(input); });
                    MenuTimeline::mark("attract_background_begin");
                } catch (const std::system_error&) {
                    scratch->cache.reset(); // no worker available, use the original build below
                }
                return true;
            });
        }
        for (const bool secondary : {false, true}) {
            enqueue([this, timed, secondary, source = &map, fs = &filesystem, types = &catalog, catalog_loaded,
                     scratch] {
                MenuTimeline::detail(secondary ? "background secondary sky" : "background primary sky");
                timed([&] { prepare_sky(secondary, *source, *fs, *types, catalog_loaded, *scratch); return true; });
                return true;
            });
            if (overlap) {
                struct PollSky final {
                    std::shared_ptr<ReadyScratch> scratch;
                    EnqueueLoadStep enqueue;
                    bool secondary;
                    bool operator()() const {
                        auto& image = scratch->sky_image;
                        if (!image.valid()) return true;
                        if (image.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                            enqueue(*this);
                            wait_load_worker();
                            return true;
                        }
                        MenuTimeline::detail(secondary ? "background secondary sky upload" : "background primary sky upload");
                        core::load_profile::Scope scope(core::load_profile::Phase::scene_environment);
                        std::shared_ptr<const assets::Texture> ready;
                        try {
                            ready = image.get();
                        } catch (const std::exception&) {
                            // A failed hint leaves diagnostics and retry to the normal texture loader.
                        }
                        auto draw = std::move(scratch->draw_sky);
                        draw(std::move(ready));
                        return true;
                    }
                };
                enqueue(PollSky{scratch, enqueue, secondary});
            }
        }
        if (overlap) {
            struct PollScene final {
                std::shared_ptr<ReadyScratch> scratch;
                EnqueueLoadStep enqueue;
                bool operator()() const {
                    if (scratch->background.valid() &&
                        scratch->background.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                        enqueue(*this);
                        wait_load_worker();
                    }
                    return true;
                }
            };
            enqueue(PollScene{scratch, enqueue});
        }
        enqueue([this, timed, source = &map, fs = &filesystem, catalog_failure, scratch, enqueue] {
            MenuTimeline::detail("background scene build");
            if (scratch->background.valid()) {
                try {
                    scratch->built = scratch->background.get();
                } catch (const std::exception& error) {
                    return fail(std::string("background scene worker failed: ") + error.what());
                }
                MenuTimeline::mark("attract_background_join");
            } else {
                timed([&] { prepare_scene(*source, *fs, catalog_failure, *scratch); return true; });
            }
            // The models of the placements decode on a reader thread while the steps below run frame by frame.
            if (scratch->cache && !scratch->built.placements.empty()) {
                try {
                    scene::ModelPrefetchOptions options;
                    options.solid_state = options_.model_prefetch_solid_state;
                    scratch->models = std::make_unique<scene::ModelPrefetch>(*fs, options);
                    for (const scene::Placement& placement : scratch->built.placements)
                        if (!placement.model_path.empty()) scratch->models->offer(placement.model_path);
                } catch (const std::exception&) {
                    scratch->models.reset(); // no reader thread: the steps decode as before
                }
            }
            // One step per placement that names a model, in placement order (the others the loop skipped).
            struct PlacementStep final {
                std::function<bool(const scene::Placement&)> prepare;
                std::shared_ptr<ReadyScratch> scratch;
                std::size_t index;
                EnqueueLoadStep enqueue;
                std::chrono::steady_clock::time_point since{std::chrono::steady_clock::now()};
                bool operator()() const {
                    const scene::Placement& placement = scratch->built.placements[index];
                    // A model a reader has or will have (the placements are asked for in the order they were offered, so a
                    // queued one is next in line) is waited for by a frame, not decoded by the main thread. A wait that
                    // outlasts every plausible decode falls through to the loader's own decode.
                    if (scratch->models && scratch->models->pending(placement.model_path)
                        && std::chrono::steady_clock::now() - since < std::chrono::seconds(60)) {
                        enqueue(*this);
                        wait_load_worker();
                        return true;
                    }
                    if (MenuTimeline::enabled()) MenuTimeline::detail("background placement " + placement.model_path);
                    core::load_profile::Scope scope(core::load_profile::Phase::scene_environment);
                    const bool ready = prepare(placement);
                    if (scratch->models) scratch->models->taken(placement.model_path);
                    return ready;
                }
            };
            const auto prepare_one = [this, source, fs, scratch](const scene::Placement& placement) {
                return prepare_placement(*source, *fs, placement, *scratch);
            };
            for (std::size_t index = 0; index < scratch->built.placements.size(); ++index) {
                if (scratch->built.placements[index].model_path.empty()) continue;
                enqueue(PlacementStep{prepare_one, scratch, index, enqueue});
            }
            enqueue([this, scratch, enqueue] {
                struct PollCleanup final {
                    EnqueueLoadStep enqueue;
                    std::shared_ptr<std::future<void>> future;
                    bool operator()() const {
                        if (future->wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                            enqueue(*this);
                            wait_load_worker();
                            return true;
                        }
                        future->get();
                        MenuTimeline::mark("attract_load_background");
                        return true;
                    }
                };
                // Every background surface has been submitted. Upload jobs own their
                // sources and the renderer can reload from the VFS independently.
                // Retire this temporary cache before the fleet reaches its peak.
                if (MenuTimeline::enabled()) {
                    std::uint64_t bytes{};
                    for (const auto& entry : textures_) {
                        const auto& image = entry.second.second;
                        if (image) for (const auto& mip : image->mips) bytes += mip.bytes.size();
                    }
                    MenuTimeline::note("menu_environment_cache", "entries=" + std::to_string(textures_.size())
                        + " bytes=" + std::to_string(bytes));
                }
                auto future = std::make_shared<std::future<void>>(std::async(std::launch::async,
                    [scratch, images = std::move(textures_)]() mutable {
                    images.clear();
                    scratch->models.reset();
                    scratch->sky_models.clear();
                    scratch->cache.reset();
                    scratch->built = {};
                }));
                enqueue(PollCleanup{enqueue, std::move(future)});
                return true;
            });
            return true;
        });
        enqueue([this, source = &map, enqueue] { return populate_ready(*source, enqueue); });
        enqueue([this, enqueue] {
            refresh_render_viewport_sizes();
            renderer_->prepare_battle_pipelines(enqueue, battle_aa);
            return true;
        });
        enqueue([this] { return finish_ready(); });
        return true;
    }
    if (!prepare_ready(host, map, filesystem, catalog, catalog_loaded, catalog_failure)) return false;
    if (!populate_ready(map, {})) return false;
    refresh_render_viewport_sizes();
    renderer_->prepare_battle_pipelines({}, battle_aa);
    return finish_ready();
}

bool EnvironmentView::prepare_ready(Node3D& host, const assets::Map& map, const vfs::Vfs& filesystem,
                            const assets::ObjectTypeCatalog& catalog, const bool catalog_loaded,
                            const std::string& catalog_failure) {
    core::load_profile::Scope scope(core::load_profile::Phase::scene_environment);
    ReadyScratch scratch;
    if (!prepare_head(host, map, filesystem, catalog_failure)) return false;
    prepare_renderer(host, filesystem);
    for (const bool secondary : {false, true}) prepare_sky(secondary, map, filesystem, catalog, catalog_loaded, scratch);
    prepare_scene(map, filesystem, catalog_failure, scratch);
    for (const scene::Placement& placement : scratch.built.placements) {
        if (placement.model_path.empty()) continue;
        if (!prepare_placement(map, filesystem, placement, scratch)) return false;
    }
    return true;
}

// --eawr-space-sweep deg_per_frame,frames[,row0,row1] (evidence only, #6972).
bool EnvironmentView::parse_sweep() {
    std::vector<double> numbers;
    std::stringstream stream(options_.sweep);
    for (std::string part; std::getline(stream, part, ',');) {
        char* end = nullptr;
        const double value = std::strtod(part.c_str(), &end);
        if (part.empty() || end != part.c_str() + part.size() || !std::isfinite(value)) {
            return fail("--eawr-space-sweep expects deg_per_frame,frames[,row0,row1]");
        }
        numbers.push_back(value);
    }
    if (numbers.size() != 2 && numbers.size() != 4) return fail("--eawr-space-sweep expects deg_per_frame,frames[,row0,row1]");
    if (numbers[1] < 1.0 || numbers[1] > 100000.0 || std::abs(numbers[0]) > 90.0) {
        return fail("--eawr-space-sweep needs 1..100000 frames and |deg_per_frame| <= 90");
    }
    Sweep sweep;
    sweep.degrees_per_frame = numbers[0];
    sweep.frames = static_cast<std::uint32_t>(numbers[1]);
    sweep.row0 = 0;
    sweep.row1 = camera_.height;
    if (numbers.size() == 4) {
        if (numbers[2] < 0.0 || numbers[3] <= numbers[2] || numbers[3] > static_cast<double>(camera_.height)) {
            return fail("--eawr-space-sweep rows must satisfy 0 <= row0 < row1 <= the capture height");
        }
        sweep.row0 = static_cast<std::uint32_t>(numbers[2]);
        sweep.row1 = static_cast<std::uint32_t>(numbers[3]);
    }
    if (options_.camera.empty() || options_.capture_path.empty() || options_.map_camera) {
        return fail("--eawr-space-sweep needs the fixed --eawr-space-camera and --eawr-capture");
    }
    if (options_.timed_frames < sweep_hold_frames + sweep.frames) {
        return fail("--eawr-space-sweep needs --eawr-map-timed-frames >= frames + "
                    + std::to_string(sweep_hold_frames));
    }
    sweep.base = camera_;
    sweep_ = std::move(sweep);
    return true;
}

bool EnvironmentView::prepare_head(Node3D& host, const assets::Map& map, const vfs::Vfs& filesystem,
                                   const std::string& catalog_failure) {
    filesystem_ = &filesystem;
    host_ = &host;
    catalog_failure_ = catalog_failure;
    environment_count_ = map.environments.size();
    if (map.environments.empty()) return fail("the space map declares no environment record");
    const assets::EnvironmentDescriptor& environment = map.environments.front();
    environment_name_ = environment.name.value_or("");
    primary_sky_ = environment.primary_sky.value_or("");
    secondary_sky_ = environment.secondary_sky.value_or("");
    light_ = space::environment_light(environment);
    if (light_) {
        const auto scale = viewer_light_scale(filesystem);
        lighting::Environment adapted{};
        adapted.lights[0].color = {light_->diffuse.x, light_->diffuse.y, light_->diffuse.z, 1.0F};
        adapted.ambient = {light_->ambient.x, light_->ambient.y, light_->ambient.z, 1.0F};
        adapted.specular = {light_->specular.x, light_->specular.y, light_->specular.z, 1.0F};
        lighting::apply_light_scale(adapted, scale);
        if (scale.sun != 1.0F) {
            light_->diffuse.x *= adapted.lights[0].color.a;
            light_->diffuse.y *= adapted.lights[0].color.a;
            light_->diffuse.z *= adapted.lights[0].color.a;
        }
        if (scale.ambient != 1.0F) light_->ambient = {adapted.ambient.r, adapted.ambient.g, adapted.ambient.b};
        if (scale.specular != 1.0F) light_->specular = {adapted.specular.r, adapted.specular.g, adapted.specular.b};
        if (scale.sun != 1.0F) {
            light_->specular.x *= scale.sun; light_->specular.y *= scale.sun; light_->specular.z *= scale.sun;
        }
    }
    fog_ = space::environment_fog(environment);
    if (environment.cloud_texture) {
        not_rendered_.push_back("cloud layer " + *environment.cloud_texture
                                + ": land weather layer; no space composition rule");
    }
    for (std::size_t index = 1; index < map.environments.size(); ++index) {
        not_rendered_.push_back("environment " + std::to_string(index) + " '"
            + map.environments[index].name.value_or("") + "': the view shows environment 0");
    }

    // Camera: the tactical bridge uses the authored space pose, unless an
    // explicit fixed camera was supplied for a capture.
    FixedCamera defaults;
    if (!options_.capture_path.empty() && options_.camera.empty()) {
        const Vector2 viewport = host.get_viewport()->get_visible_rect().size;
        defaults.width = static_cast<std::uint32_t>(camera_input::whole_viewport_extent(viewport.x));
        defaults.height = static_cast<std::uint32_t>(camera_input::whole_viewport_extent(viewport.y));
    }
    tactical_ = load_space_tactical(filesystem);
    if (!tactical_.constants) return fail("Space_Mode camera: " + tactical_.failure);
    default_camera_ = space::default_space_camera(map, tactical_.values, defaults.width, defaults.height);
    if (!options_.camera.empty()) {
        const space::CameraParse parsed = space::parse_camera(options_.camera, defaults.width, defaults.height);
        camera_status_ = std::string(space::to_string(parsed.status));
        if (parsed.status != space::CameraStatus::valid) {
            return fail("--eawr-space-camera is " + camera_status_);
        }
        camera_ = parsed.camera;
        camera_source_ = "--eawr-space-camera";
    } else {
        camera_ = default_camera_.camera;
        camera_status_ = std::string(space::to_string(space::validate_camera(camera_)));
        if (space::validate_camera(camera_) != space::CameraStatus::valid) {
            return fail("the default space camera is " + camera_status_);
        }
    }
    if (options_.map_camera) {
        const auto& source = *options_.map_camera;
        const Vector2 viewport = host.get_viewport()->get_visible_rect().size;
        const bool capture = !options_.capture_path.empty();
        const std::uint32_t width = capture ? defaults.width
            : static_cast<std::uint32_t>(camera_input::whole_viewport_extent(viewport.x));
        const std::uint32_t height = capture ? defaults.height
            : static_cast<std::uint32_t>(camera_input::whole_viewport_extent(viewport.y));
        auto* display = DisplayServer::get_singleton();
        bridge_ = std::make_unique<viewer::MapCameraBridge>(
            display && display->window_is_focused(), camera_input::Context::space);
        const auto fixed = options_.camera.empty() ? std::nullopt
            : std::optional<tactical::TacticalFrame>(tactical_frame(camera_));
        if (auto active = bridge_->activate(source.config, source.constants, source.bindings_json,
                width, height, fixed); !active) {
            return fail(core::format_diagnostic(active.error()));
        }
        if (!fixed) {
            camera_ = fixed_camera(bridge_->frame());
            camera_source_ = "space map camera (project config, Space_Mode XML)";
            // #82: FoC's tactical overview past Distance_Max, from Space_Mode's
            // Tactical_Overview_* tags. The camera self-tests keep the plain camera.
            if (!options_.camera_selftest && !options_.camera_terminal_baseline_test
                && !options_.camera_terminal_hold_test && !options_.camera_terminal_release_test) {
                constexpr std::string_view tactical_path = "data/xml/tacticalcameras.xml";
                auto bytes = filesystem.open(tactical_path);
                auto constants = bytes ? tactical::load_overview_constants({bytes.value(), tactical_path, ""},
                                                                           tactical::Mode::space)
                                       : core::Result<tactical::OverviewConstants>::failure(bytes.error());
                if (constants) {
                    auto overview_constants = constants.value();
                    if (source.config.halve_overview_clicks) {
                        overview_constants.clicks = eawr::viewer::owner_overview_clicks(overview_constants.clicks);
                    }
                    overview_.emplace(overview_constants);
                    overview_status_ = "off";
                } else {
                    overview_status_ = "unavailable: " + core::format_diagnostic(constants.error());
                }
            }
        }
        host.set_process_input(true);
        host.set_process_unhandled_input(true);
    }
    if (options_.saved_camera) {
        // MAT-10: the map's saved camera, at the window's size, for the whole map.
        const skirmish::AttractCamera& saved = *options_.saved_camera;
        const std::array<float, 3> target{float_of(saved.look_at_bits[0]), float_of(saved.look_at_bits[2]),
                                          -float_of(saved.look_at_bits[1])};
        const auto eye = tactical::eye_position(target, float_of(saved.distance_bits),
                                                float_of(saved.pitch_degrees_bits), float_of(saved.yaw_degrees_bits));
        const auto vertical = tactical::vertical_fov_degrees(float_of(saved.fov_degrees_bits));
        if (!eye || !vertical) return fail("the saved attract camera has no valid frame");
        const Vector2 viewport = host.get_viewport()->get_visible_rect().size;
        tactical::TacticalFrame frame{defaults.width, defaults.height, vertical.value(),
            tactical_.constants->near_clip, tactical_.constants->far_clip, eye.value(), target};
        if (viewport.x >= 1.0F && viewport.y >= 1.0F) {
            frame.width = static_cast<std::uint32_t>(camera_input::whole_viewport_extent(viewport.x));
            frame.height = static_cast<std::uint32_t>(camera_input::whole_viewport_extent(viewport.y));
        }
        locked_frame_ = frame;
        locked_default_fov_ = frame.vertical_fov_degrees;
        camera_ = fixed_camera(frame);
        camera_status_ = std::string(space::to_string(space::validate_camera(camera_)));
        if (space::validate_camera(camera_) != space::CameraStatus::valid) {
            return fail("the saved attract camera is " + camera_status_);
        }
        camera_source_ = "saved map camera (main-menu attract)";
        locked_view_ = true;
    }
    camera_ = space::environment_view_camera(camera_);
    if (!options_.sweep.empty() && !parse_sweep()) return false;
    if (!options_.capture_path.empty()) {
        // Every camera source above has the capture identity's size; the
        // root viewport is drawn at exactly that size whatever the OS window.
        pin_capture_viewport(*host.get_window(), camera_.width, camera_.height);
    }
    eye_source_ = space::source_from_render(camera_.eye);
    target_source_ = space::source_from_render(camera_.target);
    up_source_ = space::source_from_render(camera_.up);

    return true;
}

void EnvironmentView::prepare_renderer(Node3D& host, const vfs::Vfs& filesystem) {
    renderer_ = std::make_unique<GodotRenderer>(host, options_.shaders);
    install_mod_shaders(*renderer_, options_.shader_generation, options_.shader_filesystem, true);
    install_fog_curves(*renderer_, filesystem);
    renderer_->set_texture_loader([&filesystem](const assets::Source& source) -> std::optional<assets::Texture> {
        auto loaded = reload_space_texture(filesystem, source);
        if (!loaded) return std::nullopt;
        return std::move(loaded.value());
    });
    renderer_->set_model_loader([&filesystem](const assets::Source& source) -> std::optional<assets::Model> {
        auto loaded = assets::load_model(filesystem, source.logical_path);
        if (!loaded) return std::nullopt;
        return std::move(loaded.value());
    });
    startup_trace.renderer_probe(renderer_->recipe_memory_probe());
    startup_trace.texture_census_probe(renderer_->texture_census_probe());
    renderer_->set_camera(camera_);
    renderer_->set_scene_bloom(options_.bloom);
    // Independent material ambient does not change the population's lighting
    // policy or the existing sky/planet adapters (CEM-12A).
    if (light_) renderer_->set_ambient_light({light_->ambient.x, light_->ambient.y, light_->ambient.z});
    else not_rendered_.push_back("independent material ambient unavailable: environment 0 has no complete finite light record");
    renderer_->set_distance_fog(fog_);

}

void EnvironmentView::prepare_sky(const bool secondary, const assets::Map& map, const vfs::Vfs& filesystem,
                                 const assets::ObjectTypeCatalog& catalog, const bool catalog_loaded,
                                 ReadyScratch& scratch) {
    // Skies: camera-centred, scaled by their effective object type, oriented by
    // R-SKY-02 through the object rule.
    const assets::EnvironmentDescriptor& environment = map.environments.front();
    std::map<std::string, assets::Model>& sky_models = scratch.sky_models;
    {
        const std::string& name = secondary ? secondary_sky_ : primary_sky_;
        const std::string role = secondary ? "secondary_sky" : "primary_sky";
        if (name.empty()) return;
        Item missing;
        missing.role = role;
        missing.object = name;
        const assets::ObjectTypeRef* type = assets::find_object_type(catalog, name);
        const space::ModelSelection selection = space::select_model(type, catalog_loaded);
        if (selection.status != space::PlanStatus::ready) {
            missing.cause = "sky object " + std::string(space::to_string(selection.status));
            items_.push_back(std::move(missing));
            return;
        }
        const auto path = probe_reference(filesystem, "data/art/models/", selection.declared_name, model_suffixes);
        if (!path) {
            missing.cause = "no data/art/models/ record for " + selection.declared_name;
            items_.push_back(std::move(missing));
            return;
        }
        auto model = scene::VfsAssetCache(filesystem).shared_model(*path);
        if (!model) {
            missing.model = *path;
            missing.cause = core::format_diagnostic(model.error());
            items_.push_back(std::move(missing));
            return;
        }
        const auto [slot, inserted] = sky_models.emplace(role, *model.value());
        static_cast<void>(inserted);
        std::vector<space::SceneSurface> surfaces = space::scene_surfaces(slot->second,
            [this](const std::string_view program) {
                const scene::AssetAccess access{.exists = [this](const std::string_view path) {
                    return static_cast<bool>(filesystem_->stat(path)); }, .model = {}, .sha256 = {}, .particle_system = {}};
                return scene::missing_material_effect(access, program);
            }, renderer_->shader_translation_enabled()
                ? std::function<bool(const assets::Submesh&)>{[this](const assets::Submesh& value) { return renderer_->usable_shader(value); }}
                : std::function<bool(const assets::Submesh&)>{},
            [this](const std::string_view program) { return scene::mounted_effect_alias(*filesystem_, program); });
        if (options_.catalog == nullptr) {
            missing.cause = "sky object scale: effective catalog unavailable";
            items_.push_back(std::move(missing));
            return;
        }
        const auto object = options_.catalog->resolve(name, data::Category::game_object);
        const auto scale = object ? space::sky_object_scale(object.value()) : std::nullopt;
        if (!scale) {
            missing.cause = "sky object scale is invalid or object cannot be resolved";
            items_.push_back(std::move(missing));
            return;
        }
        Placed placed;
        placed.role = role;
        placed.object = name;
        placed.model_path = *path;
        placed.model = &slot->second;
        if (!sky_reach_scale_) {
            float model_radius = 0.0F;
            for (const assets::Mesh& mesh : slot->second.meshes) {
                if (!mesh.visible) continue;
                const float x = std::max(std::abs(mesh.bounds_min.x), std::abs(mesh.bounds_max.x));
                const float y = std::max(std::abs(mesh.bounds_min.y), std::abs(mesh.bounds_max.y));
                const float z = std::max(std::abs(mesh.bounds_min.z), std::abs(mesh.bounds_max.z));
                model_radius = std::max(model_radius, std::sqrt(x * x + y * y + z * z));
            }
            sky_reach_scale_ = space::latch_sky_reach(sky_reach_scale_, model_radius * *scale);
        }
        placed.scale = *scale * sky_reach_scale_.value_or(1.0F);
        placed.transform = space::object_transform(eye_source_, space::sky_orientation_degrees(environment, secondary),
                                                   placed.scale);
        if (MenuTimeline::enabled()) {
            for (const auto& surface : surfaces) {
                MenuTimeline::note("menu_sky_surface", "role=" + role + " mesh=" + surface.mesh_name
                    + " shader=" + surface.shader + " base=" + surface.base_texture
                    + " native=" + std::to_string(surface.native_geometry));
            }
        }
        // The first drawable, non-native sky layer has a known base texture.
        // Keep its CPU preparation off the menu thread while background
        // placements are built. Never speculate about shader-owned bindings.
        if (scratch.prepare_sky_image) {
            int highest = -1;
            for (const auto& mesh : placed.model->meshes) highest = std::max(highest, scene::mesh_levels(mesh.name).lod);
            const int lod = scene::selected_mesh_lod(highest, options_.mesh_detail);
            for (const auto& surface : surfaces) {
                if (!scene::mesh_lod_selected(scene::mesh_levels(surface.mesh_name), lod)) continue;
                if (surface.native_geometry || !surface.problem.empty() || surface.billboard != 0) continue;
                using Route = space::SceneRoute;
                if (surface.route != Route::meshgloss && surface.route != Route::meshadditive
                    && surface.route != Route::meshadditive2x && surface.route != Route::meshadditive_vcolor
                    && surface.route != Route::skydome) continue;
                const std::string declared = surface.base_texture;
                if (declared.empty() || textures_.contains(declared)) continue;
                const auto logical = assets::probe_texture(filesystem, declared);
                if (logical.empty()) continue;
                try {
                    scratch.sky_image = std::async(std::launch::async,
                        [fs = &filesystem, file = logical]() -> std::shared_ptr<const assets::Texture> {
                            auto normalized = prepare_environment_image(*fs, file);
                            if (!normalized) return {};
                            core::load_profile::Scope hash_scope(core::load_profile::Phase::texture_hash);
                            normalized.value().content_digest = assets::compute_texture_digest(normalized.value());
                            return std::make_shared<const assets::Texture>(std::move(normalized.value()));
                        });
                } catch (const std::system_error&) {
                    break;
                }
                scratch.draw_sky = [this, placed, declared, file = logical, layers = std::move(surfaces)]
                    (std::shared_ptr<const assets::Texture> image) {
                    if (image) textures_.try_emplace(declared, file, std::move(image));
                    compose_object(placed, layers);
                };
                return;
            }
        }
        compose_object(placed, surfaces);
    }
}

void EnvironmentView::prepare_scene(const assets::Map& map, const vfs::Vfs& filesystem,
                                    const std::string& catalog_failure, ReadyScratch& scratch) {
    // Planet and nebula placements (space::environment_family).
    if (options_.catalog == nullptr) {
        not_rendered_.push_back("planet and nebula placements: the XML catalog did not load (" + catalog_failure + ")");
    } else {
        scratch.built = scene::build(scratch.scene_input(map, filesystem, options_));
    }
}

bool EnvironmentView::prepare_placement(const assets::Map& map, const vfs::Vfs& filesystem,
                                        const scene::Placement& placement, ReadyScratch& scratch) {
    if (removed_space_record(options_.battle_start, placement.record_ordinal)) return true;
    scene::VfsAssetCache& cache = *scratch.cache;
    {
            // #3077: a catalog marker is never drawn in game, whatever model it names
            // (Death_Star_Position authors a planet-shader Death Star for the editor).
            bool background = false;
            if (!placement.object_id.empty()) {
                const auto object = options_.catalog->resolve(placement.object_id, data::Category::game_object);
                const auto tags = object ? scene::space_object_tags(object.value()) : scene::SpaceObjectTags{};
                if (tags.marker) return true;
                background = tags.background;
            }
            const assets::Model* model = cache.model(placement.model_path);
            if (model == nullptr) return true;
            if (options_.radar_background) options_.radar_background(placement, *model, map, camera_);
            const space::EnvironmentFamily family = space::environment_family(*model);
            if (family == space::EnvironmentFamily::none) return true;
            environment_records_.push_back(placement.record_ordinal);
            const assets::Placement* source = placement.record_ordinal < map.placements.size()
                ? &map.placements[placement.record_ordinal] : nullptr;
            Placed placed;
            placed.role = std::string(space::to_string(family));
            placed.backdrop = background;
            placed.object = placement.object_id;
            placed.record = placement.record_ordinal;
            placed.model_path = placement.model_path;
            placed.model = model;
            placed.scale = static_cast<float>(static_cast<double>(placement.scale_raw)
                                              / static_cast<double>(sim::math::Fixed::scale));
            if (source == nullptr || !source->position) {
                Item item;
                item.role = placed.role;
                item.object = placed.object;
                item.record = placed.record;
                item.model = placed.model_path;
                item.cause = "the placement has no position";
                items_.push_back(std::move(item));
                return true;
            }
            if (!placement.transform) {
                Item item;
                item.role = placed.role;
                item.object = placed.object;
                item.record = placed.record;
                item.model = placed.model_path;
                item.cause = "the placement has no valid sourced transform";
                items_.push_back(std::move(item));
                return true;
            }
            // R-ROT-01..03 and LZ-01: reuse the same scene matrix as props,
            // particle owners and bounds. environment_records_ prevents a second draw.
            for (std::size_t row = 0; row < 3; ++row) {
                for (std::size_t column = 0; column < 4; ++column) {
                    placed.transform[row * 4 + column] = static_cast<float>(
                        static_cast<double>(placement.transform->matrix.rows[row][column].raw())
                        / static_cast<double>(sim::math::Fixed::scale));
                }
            }
            // BML-01: a decoration stands still, keeps the normals of its file and its glow in the authored plane.
            const bool merged = placement.decoration && scene::merged_into_one_mesh(*model)
                && !space::placed_matrix_problem(placed.transform);
            assets::Model still;
            if (merged) {
                still = space::merged_decoration(*model, placed.transform);
                model = &still;
                placed.model = model;
                placed.scale = 1.0F; // the vertices carry it
                placed.transform = {1.0F, 0.0F, 0.0F, placed.transform[3], 0.0F, 1.0F, 0.0F, placed.transform[7],
                                    0.0F, 0.0F, 1.0F, placed.transform[11]};
            }
            std::vector<space::SceneSurface> surfaces = space::scene_surfaces(*model,
                [this](const std::string_view program) {
                    const scene::AssetAccess access{.exists = [this](const std::string_view path) {
                        return static_cast<bool>(filesystem_->stat(path)); }, .model = {}, .sha256 = {}, .particle_system = {}};
                    return scene::missing_material_effect(access, program);
                }, renderer_->shader_translation_enabled()
                    ? std::function<bool(const assets::Submesh&)>{[this](const assets::Submesh& value) { return renderer_->usable_shader(value); }}
                    : std::function<bool(const assets::Submesh&)>{},
                [this](const std::string_view program) { return scene::mounted_effect_alias(*filesystem_, program); });
            for (space::SceneSurface& surface : surfaces) surface.one_sided = merged;
            placed.radius = space::surface_radius(surfaces) * placed.scale;
            if (!merged && !bind_idle(placement, *model, filesystem, placed)) return false;
            compose_object(placed, surfaces);
            // Only an object that got a surface counts: a refused one must not end the view of the others.
            if (space::far_placement(placed.transform) && record_instances_.contains(placement.record_ordinal)) {
                if (background) background_range_ = true;
                else if (tactical_.constants) far_records_.push_back({placement.record_ordinal, placed.transform,
                    space::far_draw_end(tactical_.constants->far_clip, tactical_.constants->object_fade_end), false});
            }
    }

    return true;
}

bool EnvironmentView::populate_ready(const assets::Map& map, const EnqueueLoadStep& enqueue) {
    if (options_.populate) {
        SpacePopulateContext context{*renderer_, camera_, map, light_ ? &*light_ : nullptr, environment_records_,
                                     next_asset_, static_cast<sim::EntityId>(next_asset_), enqueue};
        auto populated = options_.populate(context);
        if (!populated) return fail("populate: " + core::format_diagnostic(populated.error()));
        populate_result_ = std::move(populated.value());
        auto publish = [this] {
            if (populate_result_->ready_instances) {
                populate_result_->instances = populate_result_->ready_instances();
                populate_result_->ready_instances = {};
            }
            return true;
        };
        if (enqueue) enqueue(std::move(publish));
        else if (!publish()) return false;
    }

    return true;
}

std::shared_ptr<const sim::RenderSnapshot> EnvironmentView::make_snapshot() const {
    const std::span<const sim::RenderInstance> population = populate_result_
        ? std::span<const sim::RenderInstance>(populate_result_->instances) : std::span<const sim::RenderInstance>{};
    if (beyond_instances_.empty()) {
        return std::make_shared<const sim::RenderSnapshot>(0,
            space::frame_instances(instances_, hidden_instances_, population));
    }
    std::set<std::size_t> hidden = hidden_instances_;
    hidden.insert(beyond_instances_.begin(), beyond_instances_.end());
    return std::make_shared<const sim::RenderSnapshot>(0, space::frame_instances(instances_, hidden, population));
}

FixedCamera EnvironmentView::view_camera(const FixedCamera& camera) const {
    FixedCamera result = space::environment_view_camera(camera);
    if (background_range_) result.far_plane = space::environment_far_plane;
    return result;
}

bool EnvironmentView::refresh_far_records() {
    if (far_records_.empty()) return false;
    const assets::Vec3f eye = space::source_from_render(camera_.eye);
    const assets::Vec3f target = space::source_from_render(camera_.target);
    bool changed = false;
    for (FarRecord& placed : far_records_) {
        const bool beyond = space::beyond_draw_end(placed.transform, eye, target, placed.end);
        if (beyond == placed.beyond) continue;
        placed.beyond = beyond;
        const auto found = record_instances_.find(placed.record);
        if (found == record_instances_.end()) continue;
        changed = true;
        for (const std::size_t index : found->second) {
            if (beyond) beyond_instances_.insert(index);
            else beyond_instances_.erase(index);
        }
    }
    return changed;
}

bool EnvironmentView::hide_records(const std::span<const std::uint32_t> records) {
    bool changed = false;
    for (const std::uint32_t record : records) {
        const auto found = record_instances_.find(record);
        if (found == record_instances_.end()) continue;
        for (const std::size_t index : found->second) {
            // Record and sky indices always address the stable environment vector.
            assert(index < instances_.size());
            if (index >= instances_.size()) continue;
            changed = hidden_instances_.insert(index).second || changed;
        }
    }
    return changed;
}

bool EnvironmentView::finish_ready() {
    const bool sky_drawn = std::any_of(items_.begin(), items_.end(), [](const Item& item) {
        return item.role == "primary_sky" && item.status == "drawn";
    });
    // CEM-04: an unsupported effect contributes zero passes. Keep the surface
    // diagnostics and the rest of the scene; do not invent a replacement sky.
    if (!primary_sky_.empty() && !sky_drawn) {
        not_rendered_.push_back("primary sky drew no surface; continuing without a primary sky");
        UtilityFunctions::push_warning("the primary sky drew no surface; continuing without a primary sky");
    }
    if (background_range_) {
        camera_ = view_camera(camera_); // the placements were read after the first camera
        renderer_->set_camera(camera_);
        if (sweep_) sweep_->base = camera_;
    }
    static_cast<void>(refresh_far_records());
    snapshot_ = make_snapshot();
    if (!initialize_idle()) return false;
    return true;
}

void EnvironmentView::show_live_error(const std::string& message) {
    if (!live_error_.empty()) return;
    live_error_ = message;
    UtilityFunctions::printerr(viewer_log_text("live session stopped: " + message));
    if (host_ == nullptr) return;
    auto* layer = memnew(CanvasLayer);
    host_->add_child(layer);
    auto* label = memnew(Label);
    label->set_text(String(("Live session stopped - the simulation thread failed:\n" + message).c_str()));
    label->add_theme_color_override("font_color", Color(1.0F, 0.35F, 0.3F));
    label->set_position(Vector2(16.0F, 16.0F));
    layer->add_child(label);
}

bool EnvironmentView::write_report() const {
    if (options_.report_path.empty()) return true;
    std::error_code error;
    if (!options_.report_path.parent_path().empty()) {
        std::filesystem::create_directories(options_.report_path.parent_path(), error);
    }
    std::ofstream output(options_.report_path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    const BackendInfo backend = renderer_
        ? renderer_->backend_info() : BackendInfo{"Godot 4.7.2-stable", "renderer_not_created", {}, {}, {}};
    const auto list = [](const std::vector<std::string>& values) {
        std::string text = "[";
        for (std::size_t index = 0; index < values.size(); ++index) text += (index == 0 ? "" : ", ") + json(values[index]);
        return text + "]";
    };
    const auto triple = [](const auto& value) {
        return "[" + number(value[0]) + ", " + number(value[1]) + ", " + number(value[2]) + "]";
    };
    const auto vec3 = [](const assets::Vec3f& value) {
        return "[" + number(value.x) + ", " + number(value.y) + ", " + number(value.z) + "]";
    };
    const double milliseconds = timed_seconds_ > 0.0 && options_.timed_frames > 0
        ? timed_seconds_ * 1000.0 / static_cast<double>(options_.timed_frames) : 0.0;
    std::size_t drawn = 0;
    for (const Item& item : items_) drawn += item.status == "drawn" ? 1U : 0U;
    output << "{\n  \"schema_version\": 1,\n  \"mode\": \"map\",\n"
        << "  \"status\": " << json(status_) << ",\n  \"failure\": " << json(failure_) << ",\n"
        << "  \"bad_sky_frames\": " << bad_sky_frames_ << ",\n  \"first_bad_sky_eye\": ";
    if (first_bad_sky_eye_) {
        const auto& eye = *first_bad_sky_eye_;
        output << "[" << json(std::to_string(eye.x)) << ", " << json(std::to_string(eye.y)) << ", "
               << json(std::to_string(eye.z)) << "]";
    } else output << "null";
    output << ",\n"
        << "  \"backend\": {\"engine\": " << json(backend.engine) << ", \"rendering_method\": "
        << json(backend.rendering_method) << ", \"adapter_vendor\": " << json(backend.adapter_vendor)
        << ", \"adapter_name\": " << json(backend.adapter_name) << ", \"driver_api\": " << json(backend.driver_api)
        << "},\n  \"render_profile\": " << render_profile_report()
        << ",\n  \"profile\": " << json(options_.profile) << ",\n  \"layers\": " << list(options_.layers) << ",\n"
        << "  \"map\": {\"logical_path\": " << json(options_.map_path) << ", \"sha256\": " << json(options_.map_sha256)
        << ", \"kind\": \"space\", \"semantic_complete\": " << (options_.semantic_complete ? "true" : "false") << "},\n"
        << "  \"terrain\": {\"chunks\": 0, \"status\": \"not_applicable\", \"cause\": \"a kind-2 map has no terrain\"},\n";
    if (options_.write_hud_report) options_.write_hud_report(output);
    write_shader_activation_report(output, options_.shader_receipt.get());
    output << "  \"filtered_battle_surfaces\":" << filtered_battle_surfaces_.value_or(0) << ",\n";
    write_shader_route_report(output, renderer_.get());
    output << "  \"cpu_recipe_memory\":{\"phase\":\"report\",\"scope\":\"vector_capacity_excluding_strings_allocator_gpu\",\"retained\":";
    assets::write_retained_payload(output, renderer_ ? renderer_->recipe_memory() : assets::RetainedPayload{});
    output << "},\n";
    const lighting::bloom::SceneBloom bloom = options_.bloom.value_or(lighting::bloom::SceneBloom{});
    output << "  \"scene_bloom\": {\"status\": "
        << json(!options_.bloom ? (options_.bloom_skipped_unlit ? "lighting_off" : "off") : !renderer_ ? "renderer_not_created"
                : renderer_->scene_bloom_active() ? "on" : "unsupported_backend")
        << ", \"source\": " << json(environment_count_ > 0 ? "environment 0" : "loader defaults")
        << ", \"strength\": " << number(bloom.strength) << ", \"cutoff\": " << number(bloom.cutoff)
        << ", \"size\": " << number(bloom.size) << ", \"rule\": \"docs/rendering.md#bloom\"},\n";
    write_distance_fog_report(output);
    if (populate_result_ && populate_result_->write_report) populate_result_->write_report(output);
    else output << "  \"populate\": {\"requested\": " << (options_.populate ? "true" : "false")
                << ", \"composed\": " << (populate_result_ ? populate_result_->instances.size() : 0U) << "},\n";
    if (options_.effects.write_report) options_.effects.write_report(output);
    output << "  \"space\": {\"slice\": " << json(space::environment_scene_id)
        << ", \"catalog_failure\": " << json(catalog_failure_)
        << ",\n    \"environment\": {\"index\": 0, \"count\": " << environment_count_
        << ", \"name\": " << json(environment_name_) << ", \"primary_sky\": " << json(primary_sky_)
        << ", \"secondary_sky\": " << json(secondary_sky_) << ", \"light_0\": ";
    if (light_) {
        output << "{\"rule\": \"R-LIT-01..05 of docs/behaviour/p1-effective-environment.md\", \"toward_light_source\": "
            << vec3(light_->toward_light) << ", \"diffuse\": " << vec3(light_->diffuse)
            << ", \"specular\": " << vec3(light_->specular) << ", \"ambient\": " << vec3(light_->ambient) << '}';
    } else {
        output << "null";
    }
    output << "},\n    \"effect_clock\": {\"clock\": " << json(
        populate_result_ && populate_result_->render_clock ? "admitted" : options_.real_time_clock ? "live" : "held")
        << ", \"offset\": " << options_.clock_offset << ", \"tick_at_capture\": ";
    if (effect_tick_) output << *effect_tick_; else output << "null";
    output << ", \"time_seconds\": " << (effect_tick_ ? number(space::environment_effect_time(*effect_tick_)) : "null")
        << ", \"surfaces\": " << effect_clock_assets_.size() << ", \"rule\": " << json(effect_clock_rule) << '}';
    output << ",\n    \"camera\": {\"source\": " << json(camera_source_) << ", \"status\": " << json(camera_status_)
        << ", \"input\": " << json(options_.camera) << ", \"default_policy\": " << json(space::default_camera_policy)
        << ", \"default\": {\"target_kind\": " << json(default_camera_.target_kind) << ", \"target_record\": ";
    if (default_camera_.target_record) output << *default_camera_.target_record; else output << "null";
    output << ", \"target_type\": " << json(default_camera_.target_type)
        << ", \"target_source\": " << vec3(default_camera_.target_source)
        << ", \"centre_source\": " << vec3(default_camera_.centre_source)
        << ", \"tactical\": {\"distance\": " << number(tactical_.values.distance)
        << ", \"pitch_degrees\": " << number(tactical_.values.pitch_degrees)
        << ", \"fov_degrees\": " << number(tactical_.values.fov_degrees)
        << ", \"near\": " << number(tactical_.values.near_plane) << ", \"source\": " << json(tactical_.source)
        << ", \"failure\": " << json(tactical_.failure) << "}}},\n"
        << "    \"drawn_surfaces\": " << drawn << ",\n    \"surfaces\": [";
    for (std::size_t index = 0; index < items_.size(); ++index) {
        const Item& item = items_[index];
        output << (index == 0 ? "\n      " : ",\n      ") << "{\"role\": " << json(item.role)
            << ", \"object\": " << json(item.object) << ", \"record\": ";
        if (item.record) output << *item.record; else output << "null";
        output << ", \"model\": " << json(item.model) << ", \"mesh\": " << json(item.mesh)
            << ", \"shader\": " << json(item.shader) << ", \"route\": " << json(item.route)
            << ", \"billboard\": " << item.billboard << ", \"texture\": " << json(item.texture)
            << ", \"status\": " << json(item.status) << ", \"cause\": " << json(item.cause)
            << ", \"asset\": " << item.asset << ", \"pass\": " << json(item.status == "drawn" ? to_string(item.pass) : "")
            << '}';
    }
    output << (items_.empty() ? "" : "\n    ") << "],\n    \"lens_flare_strength\": "
        << number(lens_flare_ ? lens_flare_->strength() : lens_flare_strength_) << ",\n    \"idle_placements\": [";
    for (std::size_t index = 0; index < environment_idle_.size(); ++index) {
        const auto& idle = environment_idle_[index];
        output << (index == 0 ? "" : ",") << "{\"object\":" << json(idle.object)
            << ",\"clip\":" << json(idle.clip_path) << ",\"start_frame\":" << idle.playback.start_frame
            << ",\"instances\":" << idle.instances.size() << ",\"sampled_time\":" << number(idle.pose.pose.sampled_time_seconds) << '}';
    }
    output << "],\n    \"not_rendered\": " << list(not_rendered_) << "},\n"
        << "  \"capture_identity\": {\"viewport\": {\"width\": " << camera_.width << ", \"height\": " << camera_.height
        << "}, \"png\": ";
    if (capture_size_) {
        output << "{\"width\": " << (*capture_size_)[0] << ", \"height\": " << (*capture_size_)[1] << '}';
    } else {
        output << "null";
    }
    output << ", \"camera\": ";
    if (camera_status_ == "valid") {
        output << "{\"projection\": \"perspective\", \"position\": " << triple(camera_.eye)
            << ", \"target\": " << triple(camera_.target) << ", \"up\": " << triple(camera_.up)
            << ", \"fov_degrees\": " << number(camera_.vertical_fov_degrees)
            << ", \"near\": " << number(camera_.near_plane) << ", \"far\": " << number(camera_.far_plane) << '}';
    } else {
        output << "null";
    }
    output << "},\n";
    if (bridge_) {
        output << "  \"map_camera\": {\"mode\": \"space\", \"context\": \"space\", \"steps\": "
            << bridge_->steps() << ", \"config_sha256\": " << json(options_.map_camera->config_sha256)
            << ", \"bindings_sha256\": " << json(options_.map_camera->bindings_sha256)
            << viewer::map_overview_source_members(*options_.map_camera) << "},\n";
    }
    output << "  \"frame_time\": {\"warmup_frames\": " << options_.warmup_frames
        << ", \"timed_frames\": " << options_.timed_frames << ", \"elapsed_seconds\": " << number(timed_seconds_)
        << ", \"milliseconds_per_frame\": " << number(milliseconds) << "},\n"
        << "  \"captures\": {" << (capture_hash_.empty() ? "" : "\"configured\": " + json(capture_hash_));
    for (std::size_t index = 0; index < live_captures_.size(); ++index) {
        output << (index == 0 && capture_hash_.empty() ? "" : ", ") << json(live_captures_[index].first) << ": "
               << json(live_captures_[index].second);
    }
    output << "}\n}\n";
    output.close();
    return static_cast<bool>(output);
}

// Defined after the evidence harness: the view submits only after its own
// uploads made every environment surface non-casting.
void EnvironmentView::camera_event(const viewer::camera_input::RawEvent& event) {
    if (movie_ || camera_user_locked_) return;
    if (bridge_ && overview_ && event.kind == camera_input::RawKind::mouse_wheel && event.pressed) {
        // FoC: a wheel click up zooms in; clicks out at Distance_Max count toward the overview,
        // whose levels take the wheel from the tactical camera.
        const float notches = event.factor > 0.0F ? event.factor : 1.0F;
        const float detents = event.code == camera_input::mouse_code::wheel_up ? -notches : notches;
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - overview_clock_).count();
        if (!overview_->wheel(detents, bridge_->controller().state().distance,
                              bridge_->constants().distance_max, now)) {
            return;
        }
    }
    if (bridge_) {
        if (const auto* saved = ActiveSettings::get()) {
            if (auto bound = bridge_->set_camera_keys(saved->camera_wasd); !bound) {
                failure_ = core::format_diagnostic(bound.error());
                return;
            }
            bridge_->set_mouse_options(mouse_options_from(*saved));
        }
        if (auto handled = bridge_->handle(event); !handled) failure_ = core::format_diagnostic(handled.error());
    }
}

std::optional<tactical::TacticalFrame> EnvironmentView::drawn_frame() const {
    if (!renderer_ || completed_) return std::nullopt;
    return tactical_frame(camera_);
}

std::optional<tactical::TacticalFrame> EnvironmentView::effects_frame() const {
    if (!drawn_frame() || !tactical_.constants) return std::nullopt;
    // BP-04/BP-07: a config-free replay still uses Space_Mode's laser depth
    // range. The bridge can override it, but does not establish its authority.
    const auto& constants = bridge_ && bridge_->active() ? bridge_->constants() : *tactical_.constants;
    return tactical_frame(space::environment_laser_camera(camera_, constants));
}

void EnvironmentView::focus(const float source_x, const float source_y) {
    // Source (x, y) is render (x, -y) on the battle plane.
    if (!bridge_ || completed_ || movie_) return;
    if (auto moved = bridge_->focus(source_x, -source_y); !moved) failure_ = core::format_diagnostic(moved.error());
}

void EnvironmentView::point_at(const float source_x, const float source_y) {
    if (!bridge_ || completed_) return;
    if (auto moved = bridge_->focus(source_x, -source_y); !moved) failure_ = core::format_diagnostic(moved.error());
}

std::optional<tactical::TacticalFrame> EnvironmentView::hand_back_frame() {
    if (!bridge_ || !bridge_->active() || completed_) return std::nullopt;
    if (auto zoomed = bridge_->zoom_to(presentation::camera::max_zoom); !zoomed) {
        failure_ = core::format_diagnostic(zoomed.error());
        return std::nullopt;
    }
    return bridge_->controller().tactical_frame();
}

std::optional<viewer::BattleSaveCamera> EnvironmentView::camera_save_view() const {
    return bridge_ ? bridge_->save_view() : std::nullopt;
}

std::optional<std::array<float, 3>> EnvironmentView::camera_pivot() const {
    if (!bridge_ || !bridge_->active()) return std::nullopt;
    return bridge_->controller().pivot();
}

std::optional<presentation::camera::SourceTargetBounds> EnvironmentView::camera_bounds() const {
    if (!bridge_ || !bridge_->active()) return std::nullopt;
    return bridge_->controller().source_bounds();
}

void EnvironmentView::overview_key() {
    if (overview_) overview_->toggle();
}

void EnvironmentView::movie(const bool on, const std::array<float, 3>& target) {
    if (movie_ != on) {
        movie_seconds_ = 0.0;
        if (bridge_ && on) {
            // Cancel held inputs before hiding the tactical controls. Releases
            // during movie mode must not leave a key held after Escape.
            bridge_->set_focus(false);
            bridge_->set_focus(true);
        }
    }
    // #8105: the attract's locked view has no tactical controller; its shots move the view through set_attract_pose.
    movie_ = on && ((bridge_ && bridge_->active()) || (locked_view_ && !completed_));
    if (!movie_) { movie_fov_.reset(); movie_cinematic_fov_ = false; movie_cinematic_horizontal_.reset(); movie_roll_.reset(); movie_clip_.reset(); }
    movie_target_ = target;
}

std::string EnvironmentView::overview_level() const {
    if (!overview_) return overview_status_;
    switch (overview_->level()) {
    case tactical::OverviewLevel::off: return "off";
    case tactical::OverviewLevel::overview: return "overview";
    case tactical::OverviewLevel::map: return "map";
    }
    return "off";
}

void EnvironmentView::camera_focus(const bool focused) {
    if (bridge_) bridge_->set_focus(focused);
}

void EnvironmentView::camera_sample_pointer(const float x, const float y) {
    if (bridge_) bridge_->sample_pointer(x, y);
}

void EnvironmentView::camera_clear_pointer_sample() {
    if (bridge_) bridge_->clear_pointer_sample();
}

std::optional<std::array<float, 2>> EnvironmentView::camera_pointer_hold() const {
    return bridge_ ? bridge_->pointer_hold() : std::nullopt;
}

std::optional<std::array<float, 2>> EnvironmentView::camera_take_pointer_hold_warp() {
    return bridge_ ? bridge_->take_pointer_hold_warp() : std::nullopt;
}

void EnvironmentView::camera_pointer_left() {
    if (bridge_) bridge_->pointer_left();
}

void EnvironmentView::camera_viewport(const float width, const float height) {
    if (locked_view_ && renderer_ && !completed_ && width >= 1.0F && height >= 1.0F) {
        camera_.width = static_cast<std::uint32_t>(camera_input::whole_viewport_extent(width));
        camera_.height = static_cast<std::uint32_t>(camera_input::whole_viewport_extent(height));
        locked_frame_.width = camera_.width;
        locked_frame_.height = camera_.height;
        renderer_->set_camera(camera_);
        return;
    }
    if (bridge_ && !completed_) {
        if (auto resized = bridge_->set_viewport(width, height); !resized) {
            failure_ = core::format_diagnostic(resized.error());
        }
    }
}

void EnvironmentView::set_attract_pose(const std::array<float, 3>& eye, const std::array<float, 3>& target) {
    if (!locked_view_ || completed_) return;
    locked_frame_.eye = eye;
    locked_frame_.target = target;
    attract_pose_pending_ = true;
}

std::optional<int> EnvironmentView::process(const double delta) {
    if (!renderer_ || completed_) return std::nullopt;
    // #888 perf trace: the main thread's ms in this frame's snapshot builds and renderer submit.
    using SubmitClock = std::chrono::steady_clock;
    submit_ms_ = 0.0;
    submit_snapshot_ms_ = 0.0;
    submit_counts_ = {};
    const auto submit_since = [this](const SubmitClock::time_point start) {
        submit_ms_ += std::chrono::duration<double, std::milli>(SubmitClock::now() - start).count();
    };
    if (!failure_.empty()) {
        completed_ = true;
        static_cast<void>(fail(failure_));
        return 2;
    }
    // The drawn camera, composed in two passes. The first pass is the ordinary one before the live step: it steps
    // the controller and sets the camera the live step receives. A subject-attached camera (battlecam pose, follow
    // focus) read the subject from the previous frame's live step; when the owner's hook reports that it moved
    // the camera inputs, the second pass (after the live step has composed this frame's poses, before submit)
    // recomposes the same frame from them, so the camera and the mesh are drawn from the same pose (#6448 J1).
    // The second pass takes no input, steps nothing and advances no clock.
    const auto update_camera_and_sky = [&](const FixedCamera& candidate) {
        const assets::Vec3f eye = space::source_from_render(candidate.eye);
        bool valid = std::isfinite(eye.x) && std::isfinite(eye.y) && std::isfinite(eye.z);
        for (const auto& [index, original] : sky_instances_) {
            static_cast<void>(index);
            if (!valid) break;
            const auto transform = space::safe_camera_relative_sky_transform(original, eye_source_, eye);
            const auto matrix = transform ? instance_matrix(*transform) : std::nullopt;
            if (!matrix) { valid = false; break; }
        }
        if (!valid) {
            if (!last_bad_sky_frame_ || *last_bad_sky_frame_ != frame_) {
                last_bad_sky_frame_ = frame_;
                ++bad_sky_frames_;
                if (!first_bad_sky_eye_) {
                    first_bad_sky_eye_ = eye;
                    UtilityFunctions::push_warning("EAWR-SKY-001: invalid camera-centred sky transform; retaining last good sky");
                }
            }
            // Never submit a non-finite eye; retain the preceding camera as well.
            if (!std::isfinite(eye.x) || !std::isfinite(eye.y) || !std::isfinite(eye.z)) return;
        } else {
            for (const auto& [index, original] : sky_instances_) {
                const auto transform = space::safe_camera_relative_sky_transform(original, eye_source_, eye);
                instances_[index].fixed_transform = *instance_matrix(*transform);
            }
        }
        camera_ = candidate;
        renderer_->set_camera(camera_);
    };
    const auto present_camera = [&](const bool first_pass, const bool rebuild_snapshot) -> std::optional<int> {
        if (!bridge_) return std::nullopt;
        // Pan follows the overview's drawn yaw; the tactical yaw is kept for its return.
        if (first_pass && overview_ && bridge_->active()) {
            bridge_->set_overview_view_yaw(overview_->view_yaw(bridge_->controller().yaw_degrees()));
        }
        if (first_pass && !movie_ && !camera_user_locked_) {
            // Never end a battle over a camera step (retail has no such abort): the bridge sanitises the input, skips a step it
            // cannot take and counts it; the view logs one line per kind (counts 1, 2, 4, ...).
            static_cast<void>(bridge_->step_tolerant(static_cast<float>(delta)));
            for (const auto& line : bridge_->take_skip_reports()) UtilityFunctions::print(String::utf8(line.c_str()));
        }
        // BCAM-04: the controller is not stepped in movie mode, and the drawn
        // pose is changed on a copy, so exiting exposes the unchanged tactical frame.
        tactical::TacticalFrame frame = bridge_->frame();
        if (overview_ && !movie_) {
            if (first_pass && !camera_user_locked_) overview_->advance(delta);
            const auto& bounds = bridge_->controller().render_bounds();
            // The map overview fits the larger half extent of the camera's target bounds, the
            // project's stand-in for the retail map box.
            const float half_extent = 0.5F * std::max(bounds.max_x - bounds.min_x, bounds.max_z - bounds.min_z);
            // The overview is framed about the camera's pivot.
            if (overview_->level() != tactical::OverviewLevel::off) frame.target = bridge_->controller().pivot();
            auto shown = overview_->frame(frame, bridge_->controller().yaw_degrees(), half_extent);
            if (!shown) {
                static_cast<void>(fail("tactical overview: " + core::format_diagnostic(shown.error())));
                completed_ = true;
                return 2;
            }
            frame = shown.value();
        }
        if (movie_) {
            if (first_pass) movie_seconds_ += std::max(delta, 0.0);
            frame.eye = movie_eye_;
            frame.target = movie_target_;
            frame.up = {0.0F, 1.0F, 0.0F};
            if (movie_roll_ && *movie_roll_ != 0.0F) { // BCAM-29: the up vector turns towards the view's right
                const std::array<float, 3> forward{frame.target[0] - frame.eye[0], frame.target[1] - frame.eye[1], frame.target[2] - frame.eye[2]};
                const std::array<float, 3> right{forward[1] * frame.up[2] - forward[2] * frame.up[1],
                    forward[2] * frame.up[0] - forward[0] * frame.up[2], forward[0] * frame.up[1] - forward[1] * frame.up[0]};
                const float length = std::sqrt(right[0] * right[0] + right[1] * right[1] + right[2] * right[2]);
                if (length > 1.0e-6F) {
                    const float sine = std::sin(*movie_roll_), cosine = std::cos(*movie_roll_);
                    for (std::size_t i = 0; i < 3; ++i) frame.up[i] = frame.up[i] * cosine + right[i] / length * sine;
                }
            }
            if (movie_fov_) {
                frame.vertical_fov_degrees = *movie_fov_;
            } else if (movie_cinematic_fov_ && bridge_ && frame.width > 0U && frame.height > 0U) {
                const auto vertical = tactical::cinematic_vertical_fov_degrees(
                    movie_cinematic_horizontal_.value_or(bridge_->controller().state().fov_degrees),
                    static_cast<float>(frame.width) / static_cast<float>(frame.height));
                if (vertical) frame.vertical_fov_degrees = vertical.value();
            }
            if (movie_clip_) { frame.near_plane = movie_clip_->first; frame.far_plane = movie_clip_->second; }
        }
        update_camera_and_sky(view_camera(fixed_camera(frame)));
        // The sky moved with the eye: the snapshot is rebuilt once, right before the submit (#8472).
        if (rebuild_snapshot) snapshot_stale_ = true;
        return std::nullopt;
    };
    if (const auto failed = present_camera(true, true)) return failed;
    if (sweep_ && frame_ + 1U > options_.warmup_frames) {
        // Evidence only (#6972): after the hold the fixed camera turns about its own eye every frame.
        const std::uint32_t shown = frame_ + 1U - options_.warmup_frames;
        const std::uint32_t turned = shown > sweep_hold_frames ? shown - sweep_hold_frames : 0U;
        const double yaw = sweep_->degrees_per_frame * static_cast<double>(turned) * 3.14159265358979323846 / 180.0;
        const double sine = std::sin(yaw);
        const double cosine = std::cos(yaw);
        const FixedCamera& base = sweep_->base;
        const double dx = static_cast<double>(base.target[0]) - base.eye[0];
        const double dz = static_cast<double>(base.target[2]) - base.eye[2];
        camera_ = base;
        camera_.target[0] = static_cast<float>(base.eye[0] + dx * cosine + dz * sine);
        camera_.target[2] = static_cast<float>(base.eye[2] - dx * sine + dz * cosine);
        renderer_->set_camera(camera_);
    }
    if (attract_pose_pending_) {
        // The attract's camera moved: the same view at the new eye. The skies are camera-centred,
        // so they follow the eye as a map camera's do.
        attract_pose_pending_ = false;
        snapshot_stale_ = true;
        update_camera_and_sky(view_camera(fixed_camera(locked_frame_)));
    }
    const bool admitted_clock = populate_result_ && populate_result_->render_clock;
    std::uint32_t tick = admitted_clock ? 0U
        : options_.real_time_clock ? live_idle_tick(clock_seconds_, delta) : frame_;
    const auto advance_attached = [&]() -> std::optional<int> {
        if (options_.effects.follow_lighting) options_.effects.follow_lighting(*renderer_);
        if (options_.effects.tick && !options_.effects.tick(camera_, tick)) {
            completed_ = true;
            static_cast<void>(fail("space attached effect advance failed"));
            return 2;
        }
        return std::nullopt;
    };
    // Standalone scenes keep their existing tick-before-live order. A tactical
    // population observes admission in `live` and samples its map idle clips
    // there, before posing units that can read those clips' attachment bones.
    if (!admitted_clock) {
        if (const auto failed = advance_attached()) return failed;
        if (populate_result_ && populate_result_->tick) populate_result_->tick(*renderer_, tick);
    }
    SpaceLiveUpdate live;
    // N1: the live step may leave the unit emitters' last batch running on the particle workers; whatever way this step
    // is left, the batch is finished first (on the normal path below, right after the submit).
    struct LiveFinish final {
        SpaceLiveUpdate& live;
        ~LiveFinish() {
            if (!live.finish) return;
            auto owed = std::move(live.finish);
            live.finish = nullptr;
            try {
                static_cast<void>(owed());
            } catch (...) {
            }
        }
    } live_finish{live};
    if (populate_result_ && populate_result_->live) {
        auto update = populate_result_->live(*renderer_, delta, camera_);
        if (!update) {
            completed_ = true;
            static_cast<void>(fail("live population: " + core::format_diagnostic(update.error())));
            return 2;
        }
        live = std::move(update.value());
        if (live.error) {
            show_live_error(*live.error);
            if (!options_.real_time_clock) {
                completed_ = true;
                static_cast<void>(fail("live population: " + *live.error));
                return 2;
            }
        }
        // #6448 J1: the live step has composed this frame's poses. A subject-attached camera reads them now, so the
        // drawn camera and the meshes share one pose (the sky moved with the eye: the snapshot is rebuilt before submit).
        if (finalize_camera_ && finalize_camera_()) {
            if (const auto failed = present_camera(false, true)) return failed;
        }
        if (hide_records(live.hidden_environment_records)) snapshot_stale_ = true;
        if (live.instances) {
            const auto instances_start = SubmitClock::now();
            // Keep the frame's owned vector for camera-only refreshes and stopped
            // sessions. Avoid copying it into the environment before snapshotting.
            populate_result_->instances = std::move(*live.instances);
            if (populate_result_->late) populate_result_->late(*renderer_, populate_result_->instances);
            submit_since(instances_start);
            snapshot_stale_ = true;
        }
    }
    if (admitted_clock) {
        tick = populate_result_->render_clock->sample();
        if (const auto failed = advance_attached()) return failed;
    }
    if (const auto failed = advance_effects(tick)) return failed;
    ++frame_;
    const auto submit_start = SubmitClock::now();
    // #8472: one snapshot per frame, after the camera passes and the live step have changed what it holds.
    // Use the final eye, including a subject-attached camera's second pass. Only the population
    // receives this fade. Sky, planets and nebulae are owned by the environment.
    tactical_.fade.update(movie_ || (bridge_ && bridge_->free_active()), camera_.eye, [&](const auto& fade) {
        if (populate_result_ && populate_result_->camera_fade) populate_result_->camera_fade(*renderer_, fade);
    });
    if (refresh_far_records()) snapshot_stale_ = true;
    if (snapshot_stale_) {
        const auto snapshot_start = renderer_->submit_timing_enabled() ? SubmitClock::now() : SubmitClock::time_point{};
        snapshot_ = make_snapshot();
        if (renderer_->submit_timing_enabled())
            submit_snapshot_ms_ = std::chrono::duration<double, std::milli>(SubmitClock::now() - snapshot_start).count();
        snapshot_stale_ = false;
    }
    if (lens_flare_) lens_flare_->frame(camera_, delta);
    const auto work_before = renderer_->submit_work();
    renderer_->submit(snapshot_);
    submit_since(submit_start);
    const auto work_after = renderer_->submit_work();
    submit_sent_ = work_after.transforms_sent - work_before.transforms_sent;
    if (renderer_->submit_timing_enabled()) {
        submit_counts_ = {work_after.orders_built - work_before.orders_built,
            work_after.order_sorts - work_before.order_sorts, work_after.sweeps - work_before.sweeps};
    }
    if (live.finish) {
        // N1: the join of the unit emitters' last batch and the rest of the particle frame (the submit above did not need them).
        auto owed = std::move(live.finish);
        live.finish = nullptr;
        if (auto finished = owed(); !finished) {
            completed_ = true;
            static_cast<void>(fail("live population: " + core::format_diagnostic(finished.error())));
            return 2;
        }
    }
    if (sweep_ && frame_ > options_.warmup_frames + sweep_hold_frames
        && frame_ <= options_.warmup_frames + sweep_hold_frames + sweep_->frames) {
        // Every frame after the hold, as drawn: the rows kept as <stem>.sNNN.png (the read-back lag of the
        // previous frames is a constant offset the analysis fits).
        const std::uint32_t index = frame_ - options_.warmup_frames - sweep_hold_frames - 1U;
        if (index == 0U) sweep_->start = std::chrono::steady_clock::now();
        auto capture = renderer_->capture(camera_);
        if (!capture || capture.value().png_bytes.empty()) {
            completed_ = true;
            static_cast<void>(fail(capture ? std::string("sweep capture is empty") : core::format_diagnostic(capture.error())));
            return 2;
        }
        PackedByteArray encoded;
        encoded.resize(static_cast<int64_t>(capture.value().png_bytes.size()));
        std::memcpy(encoded.ptrw(), capture.value().png_bytes.data(), capture.value().png_bytes.size());
        Ref<Image> image;
        image.instantiate();
        if (image->load_png_from_buffer(encoded) != OK || image->is_empty()
            || static_cast<std::uint32_t>(image->get_height()) < sweep_->row1) {
            completed_ = true;
            static_cast<void>(fail("sweep capture cannot be decoded or is smaller than the requested rows"));
            return 2;
        }
        const Ref<Image> rows = image->get_region(Rect2i(0, static_cast<int32_t>(sweep_->row0), image->get_width(),
            static_cast<int32_t>(sweep_->row1 - sweep_->row0)));
        const PackedByteArray png = rows->save_png_to_buffer();
        std::ostringstream suffix;
        suffix << ".s" << std::setw(4) << std::setfill('0') << index;
        std::filesystem::path path = options_.capture_path;
        path.replace_filename(ViewerPath{ViewerPath::utf8(path.stem()) + suffix.str()
            + ViewerPath::utf8(path.extension())}.native());
        if (const std::string problem = write_file(path, std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(png.ptr()), static_cast<std::size_t>(png.size())));
            !problem.empty()) {
            completed_ = true;
            static_cast<void>(fail("sweep frame " + ViewerPath::utf8(path) + " " + problem));
            return 2;
        }
        sweep_->samples.emplace_back(sweep_->degrees_per_frame * static_cast<double>(index + 1U),
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sweep_->start).count());
        if (index + 1U == sweep_->frames) {
            std::ostringstream json;
            json << "{\"schema\": \"eawr-space-sweep-v1\", \"degrees_per_frame\": " << sweep_->degrees_per_frame
                 << ", \"hold_frames\": " << sweep_hold_frames << ", \"frames\": " << sweep_->frames
                 << ", \"row0\": " << sweep_->row0 << ", \"row1\": " << sweep_->row1
                 << ", \"width\": " << camera_.width << ", \"height\": " << camera_.height
                 << ", \"vertical_fov_degrees\": " << camera_.vertical_fov_degrees << ", \"samples\": [";
            for (std::size_t at = 0; at < sweep_->samples.size(); ++at) {
                json << (at ? ", " : "") << "[" << sweep_->samples[at].first << ", " << sweep_->samples[at].second << "]";
            }
            json << "]}\n";
            const std::string text = json.str();
            std::filesystem::path sidecar = options_.capture_path;
            sidecar.replace_extension(std::filesystem::path(".sweep.json"));
            if (const std::string problem = write_file(sidecar, std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(text.data()), text.size())); !problem.empty()) {
                completed_ = true;
                static_cast<void>(fail("sweep sidecar " + ViewerPath::utf8(sidecar) + " " + problem));
                return 2;
            }
        }
    }
    if (live.capture_suffix && !options_.capture_path.empty()) {
        std::filesystem::path path = options_.capture_path;
        path.replace_filename(ViewerPath{ViewerPath::utf8(path.stem()) + *live.capture_suffix
            + ViewerPath::utf8(path.extension())}.native());
        auto capture = renderer_->capture(camera_);
        if (!capture || capture.value().png_bytes.empty()) {
            completed_ = true;
            static_cast<void>(fail(capture ? std::string("live capture is empty") : core::format_diagnostic(capture.error())));
            return 2;
        }
        if (const std::string problem = write_file(path, capture.value().png_bytes); !problem.empty()) {
            completed_ = true;
            static_cast<void>(fail("live capture " + ViewerPath::utf8(path) + " " + problem));
            return 2;
        }
        live_captures_.emplace_back(ViewerPath::utf8(path.filename()), hash_bytes(capture.value().png_bytes));
        if (render_categories::enabled) {
            // Preserve the active population before normal shutdown releases its RIDs.
            auto census_path = path; census_path += ".churn.json";
            std::ofstream census(census_path, std::ios::binary | std::ios::trunc);
            if (!census) { static_cast<void>(fail("cannot write render churn census")); return 2; }
            renderer_->write_churn_census(census);
        }
    }
    if (frame_ == options_.warmup_frames) timing_start_ = std::chrono::steady_clock::now();
    if (!live.quit && (frame_ < options_.warmup_frames + options_.timed_frames || live.hold)) return std::nullopt;
    timed_seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - timing_start_).count();
    if (!options_.capture_path.empty()) {
        auto capture = renderer_->capture(camera_);
        if (!capture || capture.value().png_bytes.empty()) {
            completed_ = true;
            static_cast<void>(fail(capture ? std::string("capture is empty") : core::format_diagnostic(capture.error())));
            return 2;
        }
        if (const std::string problem = capture_size_problem(capture.value(), camera_); !problem.empty()) {
            completed_ = true;
            static_cast<void>(fail(problem));
            return 2;
        }
        capture_hash_ = hash_bytes(capture.value().png_bytes);
        capture_size_ = {capture.value().width, capture.value().height};
        if (const std::string problem = write_file(options_.capture_path, capture.value().png_bytes); !problem.empty()) {
            completed_ = true;
            static_cast<void>(fail("requested capture " + ViewerPath::utf8(options_.capture_path) + " " + problem));
            return 2;
        }
    }
    completed_ = true;
    status_ = "space_environment_rendered";
    release();
    if (!write_report()) return 2;
    return 0;
}

void EnvironmentView::close() {
    if (completed_ || !renderer_) return;
    completed_ = true;
    status_ = "space_environment_closed";
    release();
    static_cast<void>(write_report());
    shutdown_trace::mark("close: scene released, report written");
}

} // namespace space_environment_detail

void SpaceEnvironment::close() {
    if (state_->view) state_->view->close();
}

void SpaceEnvironment::set_attract_pose(const std::array<float, 3>& eye, const std::array<float, 3>& target) {
    if (state_->view) state_->view->set_attract_pose(eye, target);
}

std::optional<presentation::camera::TacticalFrame> SpaceEnvironment::live_camera_frame() const {
    return state_->view ? state_->view->drawn_frame() : std::nullopt;
}

std::optional<presentation::camera::TacticalFrame> SpaceEnvironment::live_effects_camera_frame() const {
    return state_->view ? state_->view->effects_frame() : std::nullopt;
}

std::pair<bool, bool> space_environment_detail::EnvironmentView::pointer_mode(const bool ctrl) const {
    if (!bridge_ || !bridge_->active()) return {};
    const auto& adapter = bridge_->adapter();
    // CU-04: use held camera actions; edge scrolling does not change the art.
    const bool grab = adapter.is_held(camera_input::Action::rotate_grab);
    return {adapter.is_held(camera_input::Action::push_scroll) || (grab && !ctrl), grab && ctrl};
}

std::pair<bool, bool> SpaceEnvironment::live_camera_pointer_mode(const bool ctrl) const {
    return state_->view ? state_->view->pointer_mode(ctrl) : std::pair<bool, bool>{};
}

void SpaceEnvironment::live_camera_focus(const float source_x, const float source_y) {
    if (state_->view) state_->view->focus(source_x, source_y);
}

void SpaceEnvironment::live_camera_point_at(const float source_x, const float source_y) {
    if (state_->view) state_->view->point_at(source_x, source_y);
}

std::optional<presentation::camera::TacticalFrame> SpaceEnvironment::live_camera_hand_back_frame() {
    return state_->view ? state_->view->hand_back_frame() : std::nullopt;
}

bool SpaceEnvironment::set_live_finalize_camera(std::function<bool()> hook) {
    if (!state_->view) return false;
    state_->view->set_finalize_camera(std::move(hook));
    return true;
}

std::optional<viewer::BattleSaveCamera> SpaceEnvironment::live_camera_save_view() const {
    return state_->view ? state_->view->camera_save_view() : std::nullopt;
}

std::optional<std::array<float, 3>> SpaceEnvironment::live_camera_pivot() const {
    return state_->view ? state_->view->camera_pivot() : std::nullopt;
}

std::optional<presentation::camera::SourceTargetBounds> SpaceEnvironment::live_camera_bounds() const {
    return state_->view ? state_->view->camera_bounds() : std::nullopt;
}

double SpaceEnvironment::live_submit_ms() const { return state_->view ? state_->view->submit_ms() : 0.0; }
std::array<double, 9> SpaceEnvironment::live_submit_stages() const {
    return state_->view ? state_->view->submit_stages() : std::array<double, 9>{};
}
TranslationCounters SpaceEnvironment::live_translation_counts() const {
    return state_->view ? state_->view->translation_counts() : TranslationCounters{};
}
std::array<std::uint64_t, 3> SpaceEnvironment::live_submit_counts() const {
    return state_->view ? state_->view->submit_counts() : std::array<std::uint64_t, 3>{};
}

std::size_t SpaceEnvironment::live_submit_pieces() const {
    return state_->view ? state_->view->submit_pieces() : 0U;
}

std::uint64_t SpaceEnvironment::live_submit_sent() const { return state_->view ? state_->view->submit_sent() : 0U; }

void SpaceEnvironment::live_camera_overview_key() {
    if (state_->view) state_->view->overview_key();
}

void SpaceEnvironment::show_distance_fog(const bool shown) {
    if (state_->view) state_->view->show_distance_fog(shown);
}

void SpaceEnvironment::live_camera_movie(const bool on, const std::array<float, 3>& target) {
    if (state_->view) state_->view->movie(on, target);
}

void SpaceEnvironment::live_camera_movie_eye(const std::array<float, 3>& eye) {
    if (state_->view) state_->view->movie_eye(eye);
}
void SpaceEnvironment::live_camera_movie_fov(const std::optional<float> fov) {
    if (state_->view) state_->view->movie_fov(fov);
}
void SpaceEnvironment::live_camera_movie_roll(const std::optional<float> roll) {
    if (state_->view) state_->view->movie_roll(roll);
}
void SpaceEnvironment::live_camera_movie_clip(const std::optional<std::pair<float, float>> clip) {
    if (state_->view) state_->view->movie_clip(clip);
}

bool SpaceEnvironment::battlecam_key(const viewer::camera_input::RawEvent& event) const {
    return state_->view && state_->view->battlecam_key(event);
}
bool SpaceEnvironment::preview_key(const viewer::camera_input::RawEvent& event) const {
    return state_->view && state_->view->preview_key(event);
}

bool SpaceEnvironment::live_camera_movie() const { return state_->view && state_->view->movie(); }
std::uint64_t SpaceEnvironment::live_camera_scroll_serial() const { return state_->view ? state_->view->scroll_serial() : 0U; }

void SpaceEnvironment::live_camera_movie_cinematic_fov(const std::optional<float> horizontal_degrees) {
    if (state_->view) state_->view->movie_cinematic_fov(horizontal_degrees);
}

std::string SpaceEnvironment::live_camera_overview() const {
    return state_->view ? state_->view->overview_level() : std::string("unavailable");
}

} // namespace eawr::presentation::godot_backend
