#include "frame_timer.hpp"
#include "startup_trace.hpp"
#include "gpu_memory_trace.hpp"
#include "texture_census_journal.hpp"
#include "texture_prefetch_policy.hpp"
#include "texture_volumes.hpp"
#include "battle_content.hpp"
#include "clone_emitter_pose.hpp"
#include "map_mode.hpp"
#include "map_mode_internal.hpp"
#include "shader_activation_owner.hpp"
#include "frame_diag.hpp"
#include "render_thread_notice.hpp"
#include "diag_hub_host.hpp"
#include "eawr/presentation/camera/overview.hpp"
#include "render_profile_viewport.hpp"
#include "settings_store.hpp"
#include "viewer_path.hpp"
#include "eawr/presentation/particles/map_attachment_owner.hpp"
#include "eawr/presentation/render_categories.hpp"
#include "viewer_light_scale.hpp"

#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <utility>

#include "map_mode_ready_internal.hpp"
#include "particle_lane.hpp"
#include "menu_timeline.hpp"
#include "viewer_log_path.hpp"
#include "eawr/units/simulation_model.hpp"

namespace eawr::presentation::godot_backend {

void MapMode::State::prepare_battle_audio(Node3D& host, const EnqueueLoadStep& queue, const assets::Map* land_map) {
    const State& state = *this;
    // #84: sound by default in the interactive view, muted in a capture run.
    // MAT-18: a demo battle starts no 3D sound event, queues no speech, announcement or
    // GUI event and starts no tactical music, and mutes no bus; the menu's music and UI
    // sounds, which are the front end's, are not touched.
    const bool audible = state.audio_argument.empty() ? state.options.interactive : state.audio_argument == "on";
    // #2927: the saved volumes, when a player's view has them; FoC's 0.75 otherwise.
    BattleAudio::Options audio_options{.muted = !audible && !state.options.attract.has_value(),
                                       .attract_silent = state.options.attract.has_value()};
    audio_options.land = state.live_options.land;
    if (audio_options.land && land_map) {
        audio_options.land_environment = state.environment_record_name;
        // R-WX-03. Copy the records' scenarios before the async scan.
        for (const auto& record : land_map->environments) {
            auto& light = audio_options.land_lights.emplace_back();
            light.environment = record.name.value_or("");
            for (const auto& field : record.fields) {
                if (field.id != 0x29 || field.bytes.empty() || field.bytes.back() != std::byte{}) continue;
                if (std::find(field.bytes.begin(), field.bytes.end(), std::byte{}) != field.bytes.end() - 1) continue;
                light.scenario.assign(reinterpret_cast<const char*>(field.bytes.data()), field.bytes.size() - 1);
            }
        }
        audio_options.land_light = state.environment_record;
        if (state.environment_record < audio_options.land_lights.size())
            audio_options.land_scenario = audio_options.land_lights[state.environment_record].scenario;
        for (const auto& placement : land_map->placements) {
            if (!placement.position || placement.type_resolution != assets::TypeResolution::unique
                || placement.type_candidates.size() != 1) continue;
            const auto& point = *placement.position;
            audio_options.land_markers[placement.type_candidates.front().logical_name].push_back({point.x, point.y, point.z});
        }
    }
    audio_options.preload = state.live_options.audio_preload;
    audio_options.demand = state.live_options.audio_demand;
    audio_options.seat_factions = state.live_session->seat_factions();
    audio_options.corruption_mission = state.options.corruption_mission;
    if (const auto* saved = ActiveSettings::get()) {
        const presentation::ui::SessionValues values = presentation::ui::session_values(*saved);
        audio_options.levels.master = values.master_gain;
        audio_options.levels.sfx = values.sfx_gain;
        audio_options.levels.speech = values.speech_gain;
        audio_options.levels.music = values.music_gain;
        audio_options.voices_3d = presentation::ui::battle_audio_voice_pool(saved->gameplay.battle_audio_voices);
    }
    battle_audio = std::make_unique<BattleAudio>(host, filesystem, *catalog, audio_options);
    // Land keeps the actual weapon rows in land_content_. The presentation accessor
    // selects the same combat table used to bind the battle's effects.
    const auto& combat = *live_session->effects_combat();
    if (queue && audio_options.preload) {
        // The worker scan queues its sample batches before the next loading step.
        battle_audio->prepare_async(*live_session->tables(), combat, live_session->local_faction(),
            live_session->audio_preload_types(), queue, live_session->tsw_setup(),
            [this](const std::string& error) { return fail_ready(error); });
    } else {
        battle_audio->prepare(*live_session->tables(), combat, live_session->local_faction(),
            live_session->audio_preload_types(), queue ? &queue : nullptr, live_session->tsw_setup());
    }
}


bool MapMode::State::prepare_live_population(Node3D& host, const assets::Map& map, std::optional<eawr::viewer::MapCameraSource>& space_camera_source, std::vector<std::uint32_t>& session_records, const EnqueueLoadStep* queue) {
    // With `queue` each section below is a load step run in order between frames; the caller owns the camera slot
    // until the queued sections finish. Without a queue the sections run here at once.
    State& state = *this;
    const auto section = [&](std::function<bool()> step) {
        if (queue) { (*queue)(std::move(step)); return true; }
        return step();
    };
    // Steps outlive this call: a nested queue is a copy of the caller's, never its address.
    const EnqueueLoadStep queue_copy = queue ? *queue : EnqueueLoadStep{};
    // The battle effects' data job, from its launch (battle effects section) to its join (battle effects join section).
    // At most one of the two: this load's own job, or the data the preparation ahead of Start made (or still makes).
    struct EffectsJob final {
        std::shared_ptr<std::future<void>> own;
        std::shared_ptr<BattleEffectsAhead> ahead;
    };
    const auto effects_job = std::make_shared<EffectsJob>();
    // Queues the join of the battle effects' data job (a poll step of its own): finish_prepare, the projectile slots, and the
    // compose's copy of the placed ships.
    const auto join_battle_effects = [](State& state_ref, const EnqueueLoadStep& enqueue_ref,
                                        EffectsJob& effects) {
        if (!effects.own && !effects.ahead) return;
        State* const state_ptr = &state_ref;
        struct JoinEffects final {
            State* state;
            EnqueueLoadStep enqueue;
            EffectsJob job;
            bool operator()() const {
                const auto& ahead = job.ahead;
                if (ahead ? !ahead->done() : job.own->wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                    enqueue(*this);
                    wait_load_worker();
                    return true;
                }
                try {
                    if (!ahead) job.own->get();
                    else if (auto data = ahead->take()) state->battle_effects->adopt(std::move(**data));
                    else return state->fail_ready("battle effects preparation was stopped");
                }
                catch (const std::exception& error) {
                    return state->fail_ready(std::string("battle effects preparation failed: ") + error.what());
                }
                godot::UtilityFunctions::print("EAWR battle effects models: ", ahead ? "ahead " : "",
                    godot::String::utf8(state->battle_effects->model_looks_line().c_str()));
                state->battle_effects->finish_prepare();
                state->live_session->attach_projectile_models(*state->battle_effects);
                // The compose's copy of the placed ships, taken in the battle input section before the projectile slots
                // were added: taken again, so it is the very list the join-first order gave (slots appended at the end).
                state->space_place_at = state->live_session->placed_ships();
                return true;
            }
        };
        enqueue_ref(JoinEffects{state_ptr, enqueue_ref, std::exchange(effects, EffectsJob{})});
    };
    auto* camera_slot = &space_camera_source;
    if (!section([&state, &host, &map, camera_slot]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section opening");
    particles::EffectRegistry::set_catchup_folding_default(
        OS::get_singleton()->get_environment("EAWR_PRESENTATION_CATCHUP") != String("off"));
    // #80: the session's units are drawn from its snapshots, through
    // the placed-ship upload path.
    if (state.space_place_object || !state.space_place_at.empty()) {
        return state.fail_ready("--eawr-live-session is not composed with --eawr-space-place-object or -at");
    }
    if (!state.catalog) return state.fail_ready("--eawr-live-session requires the XML catalog, which did not load");
    state.live_options.real_time = state.options.interactive;
    state.live_options.warmup_frames = state.options.warmup_frames;
    // #1923: the loading screen covers the preparation below (BLD-10); the map is read.
    state.open_loading_screen(host, map);
    state.load_report(presentation::ui::load_stage_map, 1, 1);
    if (state.live_options.audio_pace && !state.live_options.real_time) {
        // #474: see the Options::audio_pace comment (live_session_options.hpp). A frame at
        // this rate covers exactly one tick's worth of real time, so BattleAudio's
        // requests reach Godot's real mixer on the same real schedule as the battle's
        // own tick rate, on every host.
        const double fps = static_cast<double>(sim::tactical::logical_frames_per_second)
            / state.live_options.ticks_per_frame;
        Engine::get_singleton()->set_max_fps(std::max(1, static_cast<int>(std::llround(fps))));
    }
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section session prepare");
    state.live_session = std::make_unique<LiveSessionView>(state.live_options);
    std::string live_failure;
    if (queue_copy) {
        // The preparation is steps of its own, queued behind this one (a failed step reports itself).
        if (!state.live_session->prepare_in_steps(*state.filesystem, *state.catalog, state.options.map_path,
                live_failure, queue_copy, [&state](const std::string& failure) { return state.fail_ready(failure); })) {
            return state.fail_ready(live_failure);
        }
        queue_copy([&state]() -> bool {
            state.load_report(presentation::ui::load_stage_session, 1, 1);
            return true;
        });
        return true;
    }
    if (!state.live_session->prepare(*state.filesystem, *state.catalog, state.options.map_path, live_failure)) {
        return state.fail_ready(live_failure);
    }
    state.load_report(presentation::ui::load_stage_session, 1, 1);
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section camera");
    std::string live_failure;
    if (state.options.attract) {
        // MAT-10: the map's saved camera, locked; a map without one keeps the default view.
        state.attract_camera = skirmish::attract_camera(map);
        if (state.attract_camera) state.attract_motion.emplace(*state.attract_camera);
    } else if (camera_slot && !*camera_slot && state.live_session->start_data()) {
        const auto& camera_setup = state.live_options.borrowed_battle
            ? state.live_options.borrowed_battle->replay.setup : state.live_session->start_data()->setup;
        const bool native_camera = state.live_options.borrowed_battle || camera_setup.native_scene.has_value();
        auto config = native_camera
            ? eawr::viewer::campaign_camera_config(map, camera_setup, state.live_session->local_player())
            : eawr::viewer::skirmish_camera_config(
                map, *state.live_session->start_data(), state.live_session->local_player());
        if (!config) return state.fail_ready(core::format_diagnostic(config.error()));
        (*camera_slot) = state.load_map_camera(camera::Mode::space, live_failure, &config.value());
        if (!*camera_slot) return state.fail_ready(live_failure);
        if (state.options.battle_save_view.camera) {
            const auto& camera = *state.options.battle_save_view.camera;
            auto& source = **camera_slot;
            if (camera.zoom >= 0.0F && camera.zoom <= 1.0F && camera.yaw_degrees >= source.constants.yaw_min
                && camera.yaw_degrees <= source.constants.yaw_max) {
                source.config.restored = eawr::viewer::MapCameraConfig::RestoredView{
                    camera.target, camera.zoom, camera.yaw_degrees, camera.fov_degrees};
            }
        }
    }
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section effects workers");
    // #391: the breakoff props join the placed ships before they are composed.
    // #638: the particle systems of the battle step on a small pool of their own
    // (ParticleWorkers::default_count; --eawr-live-particle-workers sets it).
    state.particle_workers = std::make_unique<ParticleWorkers>(state.live_options.particle_workers.value_or(
        ParticleWorkers::default_count(platform::ThreadWorkerAdapter::hardware_worker_count())));
    // L1.3: the particle lane over that pool. Only on the Separate render thread (there the main thread is not the
    // render thread, so RenderingServer setters from a second thread are pushes; Safe runs the owners inline) and only
    // with more than one particle worker. Decided once, here, on the main thread.
    {
        const bool separate = !godot::RenderingServer::get_singleton()->is_on_render_thread();
        const char* reason = "separate render thread";
        bool allowed = true;
        if (!separate) { allowed = false; reason = "safe"; note_safe_render_thread_request({true, true}); }
        else if (state.particle_workers->count() <= 1) { allowed = false; reason = "one particle worker"; }
        state.particle_lane = std::make_unique<ParticleLane>(*state.particle_workers, allowed, reason);
        godot::UtilityFunctions::print("EAWR particle lane ", allowed ? "on" : "off", " (", reason, ")");
    }
    state.debris_props = std::make_unique<DebrisProps>(host, *state.filesystem, *state.catalog);
    // One participant uses the retained serial pose path, without worker staging.
    state.live_session->set_pose_workers(
        state.particle_workers->count() > 1 ? state.particle_workers.get() : nullptr);
    state.debris_props->set_workers(state.particle_workers.get());
    if (auto detail = state.debris_props->set_particle_detail(state.live_options.particle_detail); !detail)
        return state.fail_ready(core::format_diagnostic(detail.error()));
    state.live_session->attach_debris(*state.debris_props);
    state.load_report(presentation::ui::load_stage_effects, 1, 5);
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy, effects_job]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section battle effects");
    // #456: so do the model projectiles' slots.
    state.battle_effects = std::make_unique<BattleEffects>(host, *state.filesystem, *state.catalog);
    state.battle_effects->set_death_clone_draw([live = state.live_session.get()](const sim::EntityId unit, const std::uint64_t tick) {
        return live->death_clone_draw(unit, tick);
    });
    state.battle_effects->set_workers(state.particle_workers.get());
    if (auto detail = state.battle_effects->set_particle_detail(state.live_options.particle_detail); !detail)
        return state.fail_ready(core::format_diagnostic(detail.error()));
    state.battle_effects->collect_axis_diagnostics(!state.options.report_path.empty());
    if (queue_copy) {
        // The data-only stage owns no Godot resources. Nothing else accesses the
        // effects until it is joined; the job keeps its inputs alive on teardown.
        try {
            auto* effects = state.battle_effects.get();
            const auto* tables = state.live_session->tables();
            const auto* combat = state.live_session->combat();
            effects_job->ahead = state.live_session->take_effects_ahead();
            if (!effects_job->ahead) effects_job->own = std::make_shared<std::future<void>>(std::async(std::launch::async,
                [effects, tables, combat] { effects->prepare_data(*tables, *combat); }));
            // The join is queued after the battle input, fog and audio sections (below), which run on this thread
            // meanwhile. None of them reads or writes what prepare_data writes (the effects' own tables, looks and
            // decoded textures); the emitters only read the particle detail set above. The join stays before the
            // population compose: attach_projectile_models adds the projectile slots to the placed ships.
            state.load_report(presentation::ui::load_stage_effects, 2, 5);
        } catch (const std::exception& error) {
            return state.fail_ready(std::string("battle effects worker failed: ") + error.what());
        }
    } else {
        state.battle_effects->prepare(*state.live_session->tables(), *state.live_session->combat());
        state.live_session->attach_projectile_models(*state.battle_effects);
        state.load_report(presentation::ui::load_stage_effects, 2, 5);
    }
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section battle input and fog");
    state.space_place_at = state.live_session->placed_ships();
    // MAT-10, WGUI-76: a demo battle takes no selection or orders, so it has no battle input.
    if (!state.options.attract) {
        state.battle = std::make_unique<BattleInput>(host);
        state.battle->restore_control_groups(state.options.battle_save_view.groups);
        state.battle->prepare(*state.filesystem, *state.catalog, *state.live_session,
                              state.options.shaders, queue_copy ? &queue_copy : nullptr);
    }
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot); static_cast<void>(queue_copy);
        MenuTimeline::detail("live section battle move feedback");
    state.load_report(presentation::ui::load_stage_effects, 3, 5);
    if (state.battle) state.battle->set_move_feedback([&state](const sim::math::Vec3& point,
        const ui::OrderMode mode, const bool double_click, const std::uint64_t tick) {
        if (state.battle_effects) state.battle_effects->move_feedback(point, mode, double_click, tick);
        if (state.hud && state.hud->minimap()) {
            const auto bounds = state.space ? state.space->live_camera_bounds() : std::nullopt;
            if (!bounds) return;
            constexpr double unit = static_cast<double>(sim::math::Fixed::scale);
            const auto centre = ui::minimap_point(ui::minimap_extents(
                bounds->min_x, bounds->max_x, bounds->min_y, bounds->max_y),
                static_cast<double>(point.x.raw()) / unit, static_cast<double>(point.y.raw()) / unit);
            state.hud->minimap()->move_feedback(centre, mode, double_click);
        }
    });
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot); static_cast<void>(queue_copy);
        MenuTimeline::detail("live section battle fog");
    // #494: the local player's fog of war in the world.
    state.live_fog = std::make_unique<LiveFogView>(host);
    state.live_fog->prepare(*state.filesystem, state.live_options.reveal, state.live_options.deploy_overlay);
    state.load_report(presentation::ui::load_stage_effects, 4, 5);
    // #76: the command bar's ability buttons read and switch the simulated abilities;
    // --eawr-live-ability-demo keeps the stand-in's staged states to look at.
    if (state.battle && !state.live_session->options().ability_demo) {
        state.battle->set_abilities(&state.live_session->abilities(), &state.live_session->abilities());
    }
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section battle audio");
    state.prepare_battle_audio(host, queue_copy);
    if (!queue_copy) state.load_report(presentation::ui::load_stage_effects, 5, 5);
        return true;
    })) return false;
    if (!section([&state, &host, &map, camera_slot, queue_copy, effects_job, join_battle_effects]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section battle effects join");
        join_battle_effects(state, queue_copy, *effects_job);
        return true;
    })) return false;
    if (queue) (*queue)([&state]() -> bool {
        state.load_report(presentation::ui::load_stage_effects, 5, 5);
        return true;
    });
    if (!section([&state, &host, &map, camera_slot]() -> bool {
        static_cast<void>(host); static_cast<void>(map); static_cast<void>(camera_slot);
        MenuTimeline::detail("live section unit emitters");
    // #394: the live units' own emitters (engines, destroyed hardpoints' damage), which
    // the static attached plan cannot run on moving units.
    if (state.options.map_effects) {
        state.unit_emitters = std::make_unique<UnitEmitters>(host, *state.filesystem,
            state.live_session->durability()->profiles);
        state.unit_emitters->collect_axis_diagnostics(!state.options.report_path.empty());
        state.unit_emitters->set_workers(state.particle_workers.get());
        // N1: the frame's own-sample batch runs without the main thread while it does the fog, HUD, audio and submit.
        state.unit_emitters->set_async_final(state.particle_workers->count() > 1);
        if (auto detail = state.unit_emitters->set_particle_detail(state.live_options.particle_detail); !detail)
            return state.fail_ready(core::format_diagnostic(detail.error()));
        // #6560: read back from the registries, so the log shows what the battle really runs with.
        const particles::ParticleDetail applied = state.unit_emitters->particle_detail();
        godot::UtilityFunctions::print("EAWR particle detail: unit emitters global=", applied.global, " local=", applied.local,
            " heat=", applied.heat ? "on" : "off", "; battle effects global=",
            state.battle_effects ? state.battle_effects->particle_detail().global : -1.0F,
            state.live_options.particle_global_given ? " (launch flag)" : " (saved settings or default)");
    }
        return true;
    })) return false;
    if (!queue) session_records = state.live_session->session_records();
    return true;
}

std::uint64_t MapMode::State::battle_picture_bytes(const RenderSettings& settings, const std::uint32_t width,
    const std::uint32_t height) const {
    const auto atlas = shadows ? static_cast<std::uint32_t>(shadow_settings(active_render_profile(), false).atlas_size) : 0U;
    return battle_target_bytes(settings, width, height)
        + battle_engine_bytes({.settings = settings, .width = width, .height = height, .shadow_atlas = atlas});
}

static void battle_picture_done() { gpu_memory_trace.first_picture(); }

// Called once per battle, in the frame that draws it first.
void MapMode::State::note_battle_picture() const {
    auto* server = godot::RenderingServer::get_singleton();
    const auto done = callable_mp_static(&battle_picture_done);
    if (!server->is_connected("frame_post_draw", done))
        server->connect("frame_post_draw", done, godot::Object::CONNECT_ONE_SHOT);
    const auto* root = render_root();
    if (root == nullptr) return;
    const auto size = root->get_texture()->get_size();
    gpu_memory_trace.picture_drawn(battle_picture_bytes(render_profile_detail::settings_of(*root),
        static_cast<std::uint32_t>(std::max(0.0F, size.x)), static_cast<std::uint32_t>(std::max(0.0F, size.y))),
        render_state().main_view_changes);
}

void MapMode::State::expect_battle_memory(const BattleFiles& files) {
    watch_main_view();
    const auto& state = render_state();
    const auto memory = GodotRenderer::gpu_memory(true);
    BattleMemoryNeed need;
    // With --eawr-vram-budget off nothing is limited, so nothing is chosen either.
    if (memory.budget.source != "off")
        need.card_bytes = memory.budget.device_bytes != 0 ? memory.budget.device_bytes : state.memory.budget_bytes;
    // The engine's other counter is that of the last picture drawn, and 0 before the first.
    need.in_use_bytes = memory.blocks_used != 0 ? memory.blocks_used : memory.device_total;
    need.files = files;
    if (const auto* root = render_root()) {
        const auto size = root->get_texture()->get_size();
        const auto width = static_cast<std::uint32_t>(std::max(0.0F, size.x));
        const auto height = static_cast<std::uint32_t>(std::max(0.0F, size.y));
        const auto profile = state.profile.value_or(RenderProfile::retail);
        // The limit on anti-aliasing as the battle will meet it: the planet of the loading screen is gone by then, and the card
        // has told its size (in a run that starts with a battle it may not have yet).
        const auto device = state.memory.device_local_bytes != 0 ? state.memory.device_local_bytes : memory.budget.device_bytes;
        const auto views = 1U + state.extra_viewports.size() - std::min(state.extra_viewports.size(), state.loading_viewports.size());
        const auto settings = budgeted_render_settings(effective_render_settings(profile, state.scene, state.override_aa,
            state.supersampling), width, height, device, views, state.memory.budget_bytes).settings;
        need.target_bytes = battle_target_bytes(settings, width, height);
        // Not after a change of the main view, and no more than a battle with these settings leaves.
        need.reused_bytes = std::min({gpu_memory_trace.kept_picture(state.main_view_changes),
            battle_picture_bytes(settings, width, height), need.in_use_bytes});
        const bool water = water_drawn == land_look::WaterLook::mirror || water_drawn == land_look::WaterLook::waves;
        need.engine_bytes = battle_engine_bytes({.settings = settings, .width = width, .height = height,
            .shadow_atlas = shadows ? static_cast<std::uint32_t>(shadow_settings(active_render_profile(), false).atlas_size) : 0,
            .screen_copy = live_options.particle_detail.heat || water, .mirror_edge = water_mirror_made,
            .ground = live_options.land});
    }
    need.files.texture_bytes = need.files.texture_bytes * battle_estimate_percent() / 100;
    need.files.model_bytes = need.files.model_bytes * battle_estimate_percent() / 100;
    need.engine_bytes += battle_growth_bytes(need.files);
    if (!GodotRenderer::memory_rule()) return gpu_memory_trace.expect_battle(need);
    const auto plan = plan_battle_memory(need, battle_overflow_now());
    GodotRenderer::plan_battle_memory(plan.overflow_bytes, plan.texture_drop);
    battle_memory.chosen = true;
    gpu_memory_trace.expect_battle(need, plan);
}

SpacePopulateHook MapMode::State::make_population_hook() {
    State& state = *this;
    return state.space_population
        ? SpacePopulateHook{[population = state.space_population.get(), filesystem = &*state.filesystem,
                             live_session = state.live_session.get(), map_state = &state,
                             effects = state.battle_effects.get(), debris = state.debris_props.get(),
                             emitters = state.unit_emitters.get(), sound = state.battle_audio.get(),
                             fog = state.live_fog.get()]
            (const SpacePopulateContext& context) -> core::Result<SpacePopulateResult> {
            // The live units' emitters ask for the assets of every classified ship. Reading and parsing them runs beside the
            // compose of the ships, which changes none of those inputs (checked before the result is used).
            // Not in a campaign battle: its reserve slots join the population after the compose.
            if (context.enqueue && emitters && live_session && map_state->live_options.emitters_ahead
                && !live_session->economy().campaign) {
                population->on_classified([population, emitters, map_state] {
                    try {
                        emitters->start_prepare(UnitEmitters::asset_inputs(*population), map_state->filesystem);
                    } catch (const std::exception&) {
                        // No thread for it: the preparation starts after the ships, as without the head start.
                    }
                });
            }
            if (live_session && !map_state->options.attract)
                population->on_files_counted([map_state](const BattleFiles& files) { map_state->expect_battle_memory(files); });
            // MT-10. Both space entry paths have finished the backdrop (MT-09). The battle owns the
            // renderer from here, even when every effect was checked and no translator was started.
            if (map_state->shader_receipt) context.renderer.set_battle_filters(map_state->shader_receipt->filters);
            if (!population->compose(context.renderer, context.map, *filesystem, context.camera,
                                     context.environment_records, context.first_asset, context.first_entity, context.enqueue)) {
                const std::string failure = population->failure();
                population->release(context.renderer);
                return core::Result<SpacePopulateResult>::failure({.code = "EAWR-VIEWER-SPACE-POPULATE",
                                                                    .message = failure, .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
            }
            auto prepare = [population, live_session, emitters, map_state, renderer = &context.renderer,
                            enqueue = context.enqueue] {
                // Preloading is optional admission. Its failures retain the composed
                // scene and a visible runtime fallback; they never cancel battle entry.
                if (live_session) {
                    static_cast<void>(live_session->warm_campaign_slots(*population, *renderer));
                    // FW-24: these props can draw immediately, including outside sensor contact.
                    // GM-04/05: use only optional budget after the roster has been admitted.
                    population->prewarm_map_textures(*renderer, live_session->unfogged_map_props());
                }
                if (emitters) {
                    core::load_profile::Scope prepare_emitters(core::load_profile::Phase::particles);
                    if (enqueue) {
                        struct PollEmitters final {
                            UnitEmitters* emitters;
                            State* state;
                            EnqueueLoadStep enqueue;
                            bool beside_ships;
                            std::chrono::steady_clock::time_point since{std::chrono::steady_clock::now()};
                            bool operator()() const {
                                if (!emitters->prepare_done()) {
                                    enqueue(*this);
                                    wait_load_worker();
                                    return true;
                                }
                                try { emitters->take_prepare(); }
                                catch (const std::exception& error) {
                                    return state->fail_ready(std::string("emitter preparation failed: ") + error.what());
                                }
                                godot::UtilityFunctions::print("EAWR emitter preparation: ", beside_ships ? "beside" : "after",
                                    " the ships, wait_ms=", std::chrono::duration<double, std::milli>(
                                        std::chrono::steady_clock::now() - since).count());
                                emitters->finish_prepare_assets();
                                state->load_report(presentation::ui::load_stage_scene, 1, 1);
                                return true;
                            }
                        };
                        try {
                            auto inputs = UnitEmitters::asset_inputs(*population);
                            const bool beside_ships = emitters->preparing(inputs);
                            if (!beside_ships) emitters->start_prepare(std::move(inputs), map_state->filesystem);
                            enqueue(PollEmitters{emitters, map_state, enqueue, beside_ships});
                        } catch (const std::exception& error) {
                            return map_state->fail_ready(std::string("emitter worker failed: ") + error.what());
                        }
                    } else {
                        emitters->prepare_assets(*population);
                        map_state->load_report(presentation::ui::load_stage_scene, 1, 1);
                    }
                }
                return true;
            };
            if (context.enqueue) context.enqueue(std::move(prepare));
            else if (!prepare()) {
                return core::Result<SpacePopulateResult>::failure({.code = "EAWR-VIEWER-SPACE-POPULATE",
                    .message = map_state->failure, .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
            }
            SpacePopulateResult result;
            result.camera_fade = [population, live_session](GodotRenderer& renderer, const viewer::SpaceCameraFade& fade) {
                population->apply_camera_fade(renderer, fade,
                    live_session ? live_session->retreat_flight_slots() : std::set<std::size_t>{});
            };
            if (context.enqueue) result.ready_instances = [population] { return population->instances(); };
            else result.instances = population->instances();
            result.tick = [population, live_session, map_state](GodotRenderer& renderer, const std::uint32_t sample) {
                // L1.3: the view runs this before `live` in the same step, so a lane job a skipped finish left in
                // flight is joined here too, before anything of this frame touches the population.
                if (map_state->particle_lane) static_cast<void>(map_state->particle_lane->join());
                population->trace_frames(map_state->perf_trace.has_value());
                if (!live_session) population->pose_units(renderer, sample);
                else if (map_state->options.attract) population->defer_unit_sample(sample);
            };
            result.release = [population, live_session, effects, debris, emitters, sound, fog](GodotRenderer& renderer) {
                if (live_session) live_session->finish();
                if (fog) fog->release();
                if (effects) effects->release();
                if (sound) sound->release();
                if (debris) debris->release();
                if (emitters) emitters->release();
                population->release(renderer);
            };
            result.write_report = [population, live_session, map_state, effects, debris, emitters,
                                   sound, fog](std::ostream& output) {
                output << "  \"story_controls_locked\": " << (map_state->story_controls_locked ? "true" : "false")
                       << ",\n  \"game_menu_open\": " << (map_state->menu_open ? "true" : "false")
                       << ",\n  \"game_menu_opens\": " << map_state->game_menu_opens << ",\n";
                population->write_report(output);
                if (live_session) live_session->write_report(output);
                if (fog) fog->write_report(output);
                if (effects) effects->write_report(output);
                if (sound) sound->write_report(output);
                if (debris) debris->write_report(output);
                if (emitters) emitters->write_report(output);
                startup_trace.write(output);
                gpu_memory_trace.write(output);
                if (map_state->battle && map_state->space) map_state->battle->write_report(output, *map_state->space);
            };
            if (live_session) {
                if (!map_state->options.attract) result.render_clock = &live_session->render_clock();
                // State owns these borrowed components through the final frame; release never invokes the probe.
                if (MemoryAttribution::enabled()) {
                    live_session->memory_capacity_probe([sound, fog, map_state] {
                    diagnostics::MemoryCapacity result;
                    if (sound) result.append(sound->memory_capacity());
                    if (fog) result.append(fog->memory_capacity());
                    if (map_state->hud) result.append(map_state->hud->memory_capacity());
                    return result;
                    });
                    live_session->owner_census_probe([emitters, map_state, renderer = &context.renderer](diagnostics::OwnerCensus& output) {
                        scene::VfsAssetCache(*map_state->filesystem).owner_census(output);
                        renderer->owner_census(output);
                        if (map_state->battle) map_state->battle->owner_census(output);
                        if (map_state->space) map_state->space->owner_census(output);
                        if (map_state->particles) map_state->particles->owner_census(output);
                        if (emitters) emitters->owner_census(output);
                        for (const auto& player : map_state->unit_clips) {
                            if (!output.step(diagnostics::OwnerCensus::animation)) break;
                            if (player) player->owner_census(output);
                        }
                        for (const auto& clip : map_state->attached_owners.clips) {
                            if (!output.step(diagnostics::OwnerCensus::animation)) break;
                            if (clip.player) clip.player->owner_census(output);
                        }
                        // XML can own far more distinct small ranges than the other
                        // families. Let it consume the remaining bounded slots last.
                        if (map_state->catalog) map_state->catalog->owner_census(output);
                    });
                }
                // The session starts once its units are composed (#80).
                std::string live_failure;
                live_session->trace_frames(map_state->perf_trace.has_value());
                // With a load queue, the session's own start (the world build and the AI host's Lua start, about a
                // second on a big mod chain) runs on a worker and a polling step finishes it; the steps queued after
                // this one still run after the session has started, as they did when it started in this callback.
                const bool queued_start = static_cast<bool>(context.enqueue);
                if (!live_session->begin_start(live_failure, queued_start)) {
                    population->release(context.renderer);
                    return core::Result<SpacePopulateResult>::failure(
                        {.code = "EAWR-VIEWER-LIVE-SESSION", .message = live_failure, .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                }
                const auto finish_start = [live_session, population, map_state]() -> bool {
                    std::string finish_failure;
                    if (!live_session->finish_start(finish_failure)) return map_state->fail_ready(finish_failure);
                    // start() keeps standalone admission paused at tick 0 until the existing loading gate.
                    // The probe never changes that gate or samples an already running borrowed feed.
                    live_session->capture_memory_capacity_post_load(*population);
                    // The rig's live-quit driver waits for this line before it lets the battle run.
                    godot::UtilityFunctions::print("EAWR live session started");
                    return true;
                };
                if (queued_start) {
                    struct PollStart final {
                        LiveSessionView* live;
                        EnqueueLoadStep enqueue;
                        std::function<bool()> finish;
                        bool operator()() const {
                            if (!live->start_ready()) {
                                enqueue(*this);
                                wait_load_worker();
                                return true;
                            }
                            return finish();
                        }
                    };
                    context.enqueue(PollStart{live_session, context.enqueue, finish_start});
                } else {
                    std::string finish_failure;
                    if (!live_session->finish_start(finish_failure)) {
                        population->release(context.renderer);
                        return core::Result<SpacePopulateResult>::failure(
                            {.code = "EAWR-VIEWER-LIVE-SESSION", .message = finish_failure, .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                    }
                    live_session->capture_memory_capacity_post_load(*population);
                    godot::UtilityFunctions::print("EAWR live session started");
                }
                if (effects) {
                    effects->set_late_shots(population);
                    result.late = [effects](const GodotRenderer& renderer, std::vector<sim::RenderInstance>& instances) {
                        effects->place_late_shots(renderer, instances);
                    };
                }
                result.live = [population, live_session, effects, debris, emitters, sound, fog,
                               map_state](GodotRenderer& renderer, const double delta,
                                          const FixedCamera& camera) {
                    // L1.3: a lane job a skipped finish left in flight is joined before anything touches the population
                    // (the view's finish runs on every exit of its step, so this is a backstop for the invariant).
                    if (map_state->particle_lane) static_cast<void>(map_state->particle_lane->join());
                    renderer.measure_submit(map_state->perf_trace.has_value(), PerfTrace::fine_particle_timings());
                    live_session->trace_frames(map_state->perf_trace.has_value());
                    population->trace_frames(map_state->perf_trace.has_value());
                    if (sound) sound->trace_frames(map_state->perf_trace.has_value());
                    map_state->fog_ms = 0.0;
                    map_state->audio_ms = 0.0;
                    // The renderer gets this frame's live poses once the particles run (below), so they start sooner.
                    // A frame that ends before that, by a failure or an exception, keeps none of them.
                    struct PoseHold final {
                        SpacePopulation& population;
                        explicit PoseHold(SpacePopulation& owner) noexcept : population(owner) { population.hold_live_poses(true); }
                        ~PoseHold() { population.drop_held_poses(); }
                        PoseHold(const PoseHold&) = delete;
                        PoseHold& operator=(const PoseHold&) = delete;
                    } pose_hold{*population};
                    auto update = live_session->frame(*population, renderer, delta);
                    population->hold_live_poses(false);
                    if (startup_trace.pending()) {
                        const auto costs = live_session->tick_costs_after(0);
                        if (!costs.empty()) {
                            double lua = 0.0, fog_cost = 0.0;
                            for (const auto& phase : costs.front().phases) {
                                if (phase.name == "lua") lua = phase.ms;
                                if (phase.name == "fog") fog_cost = phase.ms;
                            }
                            startup_trace.first_tick(costs.front().total_ms, lua, fog_cost);
                        }
                    }
                    if (map_state->options.setup && !map_state->options.interactive && live_session->battle_end()
                        && live_session->battle_end()->ended_frame) {
                        live_session->quit();
                        if (update) update.value().quit = true;
                    }
                    // N1: the work that reads neither the unit emitters nor the particle workers, the "window": the fog
                    // plane, the HUD and, with `split_audio`, the battle audio up to its combat sounds. While the
                    // unit emitters' final batch runs on the particle workers it runs on this thread; otherwise it
                    // runs once the emitters' frame is done (the same work, in the same order among itself).
                    // Returns whether the audio's combat half is owed.
                    // L1.1: the player's gesture feedback is taken in the frame's pre phase, before the kick, so the
                    // window and everything after it only read what the pre phase left.
                    decltype(live_session->take_ability_clicks()) ability_clicks;
                    decltype(live_session->take_reinforcement_feedback()) reinforcement_feedback;
                    const auto window = [&](const bool split_audio) -> bool {
                        // #494: the fog plane follows this frame's snapshot before it is drawn.
                        if (fog && update && !update.value().error) {
                            FrameTimer timer(map_state->perf_trace ? &map_state->fog_ms : nullptr);
                            fog->frame(*live_session, map_state->space ? map_state->space->live_camera_bounds()
                                                                       : std::nullopt,
                                map_state->hud && map_state->hud->production() && map_state->hud->production()->pane_open(),
                                map_state->battle && map_state->battle->placing().has_value());
                        }
                        // #453, #459: the HUD shows this frame's time panel and outcome.
                        {
                            FrameTimer timer(map_state->perf_trace ? &map_state->hud_ms : nullptr, true);
                            SumLapTimer lap(map_state->hud_lap_slots());
                            map_state->sync_battle_hud();
                            lap.mark(hud_trace::battle_state);
                        }
                        if (!split_audio || !effects) return false;
                        // #84: the frame's sounds and the unit responses to the player's gestures (taken in the pre phase).
                        if (!sound) return false;
                        FrameTimer timer(map_state->perf_trace ? &map_state->audio_ms : nullptr, true);
                        sound->set_cinematic_focus(map_state->space && map_state->space->live_camera_movie()
                            ? map_state->movie_subject : sim::invalid_entity_id);
                        return sound->frame_before_combat(*live_session, map_state->battle ? map_state->battle->take_acknowledgements()
                                                                      : std::vector<BattleInput::Acknowledgement>{},
                                     std::move(ability_clicks), camera, delta, std::move(reinforcement_feedback));
                    };
                    const auto& battle = live_session->battle_frame();
                    map_state->particle_ms = 0.0;
                    map_state->emitter_frame_ms = map_state->effects_frame_ms = map_state->debris_frame_ms = 0.0;
                    GodotParticleBackend::begin_frame_measurement(map_state->perf_trace.has_value());
                    const bool fine_particles=map_state->perf_trace.has_value()&&PerfTrace::fine_particle_timings();
                    if (emitters) emitters->measure_particles(fine_particles);
                    if (effects) effects->measure_particles(fine_particles);
                    if (debris) debris->measure_particles(fine_particles);
                    if (emitters) emitters->measure_preparation(map_state->perf_trace.has_value());
                    if (effects) effects->measure_preparation(map_state->perf_trace.has_value());
                    if (!update || update.value().error || !battle.latest) {
                        if (!population->send_held_poses(renderer) && update) {
                            return core::Result<SpaceLiveUpdate>::failure(live_session->frame_failure(population->failure()));
                        }
                        static_cast<void>(window(false));
                        return update;
                    }
                    // The ability clicks are taken every frame a battle frame runs so a run without battle audio keeps none.
                    if (effects) {
                        ability_clicks = live_session->take_ability_clicks();
                        reinforcement_feedback = live_session->take_reinforcement_feedback();
                    }
                    // L1.2: what the particle owners read of the main thread's state, handed over once per frame: the
                    // snapshot history as of now (one lock), the cameras' culling planes and the engine's process frame,
                    // latched on the three backends until this frame's particle work is done (finish below). The owners
                    // still run inline on this thread, so every value equals what they read for themselves before.
                    const auto frame_input = std::make_shared<ParticleFrameInput>();
                    const auto latches = std::make_shared<ParticleLatches>(ParticleLatches::Backends{
                        emitters ? emitters->particle_backend() : nullptr, effects ? effects->particle_backend() : nullptr,
                        debris ? debris->particle_backend() : nullptr});
                    {
                        auto& input = *frame_input;
                        input.presented_tick = battle.presented_tick;
                        input.alpha = battle.alpha;
                        input.reached = battle.reached;
                        input.previous = battle.previous;
                        input.latest = battle.latest;
                        input.history = live_session->history_copy();
                        input.camera = camera;
                        input.effects_camera = camera;
                        if (map_state->space) {
                            if (const auto tactical_frame = map_state->space->live_effects_camera_frame()) {
                                input.effects_camera.near_plane = tactical_frame->near_plane;
                                input.effects_camera.far_plane = tactical_frame->far_plane;
                            }
                        }
                        input.viewer = live_session->local_player();
                        input.reveal = live_session->options().reveal;
                        input.unfogged_props = live_session->unfogged_map_props();
                        input.perf_trace = map_state->perf_trace.has_value();
                        input.fine_particles = fine_particles;
                        // L1.3: the owners' frames go to the lane thread when it is on (Separate render thread, more than one
                        // particle worker) and nothing diagnostic reads the particle state between the owners.
                        input.lane = map_state->particle_lane && map_state->particle_lane->allowed()
                            && latches->lane_attachable() && !render_categories::enabled
                            && render_categories::ablation == "off";
                        latches->capture(input);
                        latches->apply(input);
                    }
                    // The frame's own state for the particle owners, written once in the pre phase: every owner call below
                    // reads this input (and the frame's const session state) only. The closures own pointers and
                    // shared_ptrs by value, so the same call runs inline here and, with the lane, on the lane thread.
                    // Values equal what the owners read for themselves before the input existed.
                    const auto retiring = std::make_shared<const std::vector<std::size_t>>(live_session->retiring_ships());
                    if (emitters) emitters->set_clone_ships(live_session->clone_ships());
                    const auto emitter_frame = [live_session, population, effects, emitters, frame_input]() -> bool {
                        const auto& in = *frame_input;
                        return emitters->frame(*population, in.reached,
                            [input = frame_input.get()](const std::uint64_t tick) { return input->snapshot_at(tick); },
                            in.viewer, *in.previous, *in.latest,
                            // #421: a death clone's pose and clip pose at a sample's tick.
                            [live_session, population, emitters](const std::size_t ship, const double tick)
                                -> std::optional<UnitEmitters::ClonePose> {
                                return clone_emitter_pose(*live_session, *population, *emitters, ship, tick);
                            },
                            // #456: a model projectile's pose at a sample's tick.
                            [input = frame_input.get(), population, effects](const std::size_t ship, const double tick)
                                -> std::optional<ProjectileSample> {
                                if (effects == nullptr) return std::nullopt;
                                return effects->projectile_model_pose_at(*population, ship,
                                    [input](const std::uint64_t at) { return input->snapshot_at(at); }, tick);
                            },
                            [effects](const ProjectileSample::Stamp posed) { effects->record_projectile_pose(posed); },
                            in.camera, in.presented_tick, in.reveal,
                            [live_session](const sim::EntityId entity) { return live_session->unit_opacity(entity); },
                            in.unfogged_props,
                            [effects](const std::size_t ship) {
                                return effects ? effects->projectile_model_opacity(ship) : 0.0F;
                            },
                            [live_session](const std::size_t ship) { return live_session->clone_birth_tick(ship); },
                            [input = frame_input.get(), effects](const std::size_t ship) -> std::optional<std::pair<double, std::uint64_t>> {
                                return effects ? effects->projectile_model_birth(ship, *input->latest,
                                    [input](const std::uint64_t tick) { return input->snapshot_at(tick); })
                                    : std::nullopt;
                            },
                            [live_session](const sim::EntityId entity) { return live_session->engine_brightness_override(entity); });
                    };
                    // #80: the frame's shots, hits and explosions, from the snapshots only. L1.2: near/far from the camera
                    // frame as the pre phase read it (one value per frame).
                    const auto effects_frame = [live_session, population, effects, frame_input, retiring]() -> bool {
                        const auto& in = *frame_input;
                        effects->note_wreck_ends(live_session->wreck_ends_after(effects->wreck_ends_noted()));
                        effects->set_clones([population, retiring](const sim::EntityId unit, const std::string& bone)
                                -> std::optional<BattleEffects::CloneBone> {
                            const auto posed = population->clone_bone_frame(unit, bone, *retiring);
                            if (!posed) return std::nullopt;
                            return BattleEffects::CloneBone{{particles::source_emitter_frame(posed->frame.transform),
                                posed->frame.visible}, posed->named};
                        });
                        return effects->frame(in.reached, *in.previous, *in.latest, in.alpha,
                            [live_session](const sim::EntityId entity) { return live_session->unit_frame(entity); },
                            in.camera, in.presented_tick,
                            [input = frame_input.get()](const std::uint64_t tick) { return input->snapshot_at(tick); },
                            [population, retiring](const sim::EntityId entity, const std::uint32_t bone)
                                -> std::optional<BattleEffects::ContactBoneFrame> {
                                const auto posed = population->live_bone_frame(entity, bone, *retiring);
                                if (!posed) return std::nullopt;
                                return BattleEffects::ContactBoneFrame{
                                    particles::source_emitter_frame(posed->transform), posed->visible};
                            }, &in.effects_camera);
                    };
                    // #429: the clones that left this frame go once the emitters ran the samples they still stood in and the
                    // battle effects ran, which read the ships still owed their retirement as retired (`retiring`), so the
                    // retirement is a pure tail of the frame, on the main thread (it writes the population).
                    const auto retire_clones = [live_session, population, emitters, renderer_pointer = &renderer] {
                        FrameTimer retirement(emitters ? emitters->clone_retire_timer() : nullptr);
                        live_session->retire_clones(*population, *renderer_pointer, [population, emitters](const std::size_t ship) {
                            return !emitters || emitters->retire_clone(ship, population->terminal_clip_bones(ship));
                        });
                    };
                    // #638: the perf trace's particle_ms, the main thread's time in the unit
                    // emitters', battle effects' and breakoff props' frames below.
                    using ParticleClock = std::chrono::steady_clock;
                    const auto particle_since = [map_state](const ParticleClock::time_point start) {
                        map_state->particle_ms
                            += std::chrono::duration<double, std::milli>(ParticleClock::now() - start).count();
                    };
                    core::load_profile::Scope startup_particles(core::load_profile::Phase::particles);
                    auto particle_start = ParticleClock::now();
                    // Merged additive draws (opt-in) are submitted once, after every particle owner of
                    // the frame has run; a no-op while no backend merges.
                    struct MergedFlush final {
                        bool armed{true};
                        ~MergedFlush() { if (armed) GodotParticleBackend::flush_merged(); }
                    } merged_flush;
                    if (map_state->battle) map_state->battle->follow_waypoint_lighting(renderer);
                    if (emitters) emitters->follow_lighting(renderer);
                    // L1.3: the particle lane. One kick here, one join in the frame's finish (J1, after the view's submit),
                    // the three owners' frames, the flush of the merged draws and the lane's own counters in between on
                    // the lane thread. Separate render thread only (decided once at creation); everything else runs inline.
                    struct LaneFrame final {
                        ParticleFrameOutput out;
                        bool settled{};
                    };
                    const auto lane_frame = std::make_shared<LaneFrame>();
                    bool on_lane = false;
                    if (frame_input->lane) {
                        // A nested async batch from the lane thread would find the lane busy: not even attempted.
                        if (emitters) emitters->set_async_final(false);
                        on_lane = map_state->particle_lane->kick(
                            [emitter_frame, effects_frame, emitters, effects, debris, frame_input, lane_frame] {
                                const auto& input = *frame_input;
                                ParticleFrameOutput& out = lane_frame->out;
                                // This thread's own thread_local frame counters; main merges them after the join.
                                GodotParticleBackend::begin_frame_measurement(input.perf_trace);
                                // The merged flush and this thread's counters leave the job on every exit, a failure included.
                                struct Flush final {
                                    ParticleFrameOutput& out;
                                    bool armed{true};
                                    void flush() noexcept { if (armed) { armed = false; GodotParticleBackend::flush_merged(); } }
                                    ~Flush() {
                                        flush();
                                        out.upload_work = GodotParticleBackend::frame_work();
                                    }
                                } flush{out};
                                const auto fail = [&out](const char* const code, std::string message) {
                                    out.ok = false;
                                    out.failure_code = code;
                                    out.failure = std::move(message);
                                };
                                {
                                    FrameTimer timer(input.perf_trace ? &out.emitter_ms : nullptr);
                                    if (emitters && !emitter_frame()) {
                                        fail("EAWR-VIEWER-UNIT-EMITTERS", emitters->failure());
                                        return;
                                    }
                                }
                                if (!effects) return;
                                {
                                    FrameTimer timer(input.perf_trace ? &out.effects_ms : nullptr);
                                    if (!effects_frame()) {
                                        fail("EAWR-VIEWER-BATTLE-EFFECTS", effects->failure());
                                        return;
                                    }
                                }
                                // #391: the breakoff props' fires and explosions.
                                if (debris) {
                                    FrameTimer timer(input.perf_trace ? &out.debris_ms : nullptr);
                                    if (!debris->effects(input.camera, input.presented_tick)) {
                                        fail("EAWR-VIEWER-BREAKOFF-PROPS", debris->failure());
                                        return;
                                    }
                                }
                            });
                        if (on_lane) merged_flush.armed = false; // the lane flushes
                    }
                    if (!on_lane) {
                        // Inline: Safe, one particle worker, diagnostics, no lane, or a lane that could not start.
                        if (emitters) {
                            emitters->set_async_final(map_state->particle_workers && map_state->particle_workers->count() > 1);
                        }
                        FrameTimer emitter_timer(map_state->perf_trace ? &map_state->emitter_frame_ms : nullptr);
                        // #394: the units' engine and damage emitters, at the poses just drawn.
                        if (emitters && !emitter_frame()) {
                            return core::Result<SpaceLiveUpdate>::failure(
                                {.code = "EAWR-VIEWER-UNIT-EMITTERS", .message = emitters->failure(), .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                        }
                        emitter_timer.finish();
                    }
                    particle_since(particle_start);
                    // Joins at once on a frame the view captures or the player quits: nothing is left running when the
                    // last frame ends. Every other lane frame joins in the view, after its submit.
                    const auto settle_lane = [map_state, lane_frame] {
                        if (lane_frame->settled) return;
                        lane_frame->settled = true;
                        ParticleFrameOutput& out = lane_frame->out;
                        if (const auto run = map_state->particle_lane->join()) {
                            out.lane_wall_ms = run->wall_ms;
                            out.lane_start_delay_ms = run->start_delay_ms;
                            out.lane_join_wait_ms = run->join_wait_ms;
                            out.lane_violations = run->violations;
                            out.lane_main_help_ms = run->main_help_ms;
                            out.lane_main_help_tasks = run->main_help_tasks;
                            if (!run->ok) {
                                // A job that threw is not an owner failure: the match goes on, the lane is off from now on.
                                out.ok = false;
                                godot::UtilityFunctions::print("EAWR particle lane off (exception: ", run->failure.c_str(), ")");
                            }
                        }
                        map_state->lane_wall_ms = out.lane_wall_ms;
                        map_state->lane_start_delay_ms = out.lane_start_delay_ms;
                        map_state->lane_join_wait_ms = out.lane_join_wait_ms;
                        map_state->lane_violations = out.lane_violations;
                        map_state->lane_main_help_ms = out.lane_main_help_ms;
                        map_state->lane_main_help_tasks = out.lane_main_help_tasks;
                        map_state->lane_retirement_ms = out.upload_work.retirement_ms;
                        map_state->emitter_frame_ms = out.emitter_ms;
                        map_state->effects_frame_ms = out.effects_ms;
                        map_state->debris_frame_ms = out.debris_ms;
                        // The main thread's time in the particles is what it spent kicking and waiting.
                        map_state->particle_ms += out.lane_join_wait_ms;
                        GodotParticleBackend::add_frame_work(out.upload_work);
                    };
                    // Until the finish below owns the particle work, every way out of here (an exception from the renderer
                    // included) ends that work first: it reads the latches, which go with this frame's locals.
                    struct UnfinishedParticles final {
                        const decltype(settle_lane)& settle;
                        const decltype(emitters)& owner;
                        const SpacePopulation& population;
                        bool lane{}, armed{true};
                        void end() {
                            armed = false;
                            if (lane) settle();
                            else if (owner && owner->final_pending()) static_cast<void>(owner->finish_frame(population));
                        }
                        ~UnfinishedParticles() {
                            if (!armed) return;
                            try {
                                end();
                            } catch (...) { // the first error is the one that counts
                            }
                        }
                    } unfinished{settle_lane, emitters, *population, on_lane};
                    const bool immediate = on_lane && (update.value().quit || update.value().capture_suffix.has_value());
                    if (immediate) settle_lane();
                    // The emitters' last batch may still run on the particle workers (or the whole particle frame on the
                    // lane): the window work meanwhile, then the rest of the frame (finish below), in the view after its
                    // submit when the work is async.
                    const bool pending = on_lane ? !immediate : emitters && emitters->final_pending();
                    // The particles read the population's poses, never the renderer's.
                    if (!population->send_held_poses(renderer)) {
                        unfinished.end();
                        return core::Result<SpaceLiveUpdate>::failure(live_session->frame_failure(population->failure()));
                    }
                    const bool combat_owed = window(true);
                    // The rest owns the merged flush from here, at its end (also on a failure).
                    merged_flush.armed = false;
                    // L1.3: the main thread can read the posed ship boxes during the lane.
                    auto finish_lane = [live_session, effects, sound, map_state, combat_owed, latches,
                                        lane_frame, settle_lane, retire_clones, population, retiring]() -> core::Result<void> {
                        // The frame's latches go back to the live values when the particle work ends, on every exit.
                        struct LatchRelease final {
                            ParticleLatches& latches;
                            ~LatchRelease() { latches.clear(); }
                        } latch_release{*latches};
                        // Ordinary space frames: build the pick list on main while the lane still works.
                        // Both only read the posed population. If retirement may change it, keep the
                        // normal post-retirement build. Capture and quit frames already settled above.
                        if (!lane_frame->settled && retiring->empty() && map_state->battle) {
                            try {
                                FrameTimer timer(map_state->perf_trace ? &map_state->hud_ms : nullptr, true);
                                SumLapTimer lap(map_state->hud_lap_slots());
                                map_state->battle->prepare_space_picks(*live_session, *population);
                                lap.mark(hud_trace::picks);
                                // Pose data only. Radar permission and selection follow battle input as usual.
                                map_state->prepare_minimap_squadrons();
                            } catch (...) {
                                settle_lane(); // the lane must release its inputs before the latches clear
                                throw;
                            }
                        }
                        settle_lane();
                        const ParticleFrameOutput& out = lane_frame->out;
                        retire_clones();
                        if (!out.failure_code.empty()) {
                            return core::Result<void>::failure({.code = out.failure_code, .message = out.failure, .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                        }
                        if (sound && effects && combat_owed && out.ok) {
                            FrameTimer timer(map_state->perf_trace ? &map_state->audio_ms : nullptr, true);
                            sound->frame_combat(*live_session, effects->take_terminal_sounds());
                        }
                        return core::Result<void>::success();
                    };
                    auto finish = [population, live_session, effects, debris, emitters, sound, map_state, combat_owed,
                                   frame_input, latches, effects_frame, retire_clones]() -> core::Result<void> {
                        // L1.2: the frame's latches go back to the live values when the particle work ends, on every exit.
                        struct LatchRelease final {
                            ParticleLatches& latches;
                            ~LatchRelease() { latches.clear(); }
                        } latch_release{*latches};
                        const auto& input = *frame_input;
                        using FinishClock = std::chrono::steady_clock;
                        const auto finish_since = [map_state](const FinishClock::time_point start) {
                            map_state->particle_ms
                                += std::chrono::duration<double, std::milli>(FinishClock::now() - start).count();
                        };
                        core::load_profile::Scope finish_particles(core::load_profile::Phase::particles);
                        // The merged draws are flushed explicitly at the end of the kick block, after the debris; the guard
                        // keeps the flush on a failure exit.
                        struct FinishFlush final {
                            bool armed{true};
                            void flush() noexcept { if (armed) GodotParticleBackend::flush_merged(); armed = false; }
                            ~FinishFlush() { flush(); }
                        } finish_flush;
                        auto finish_start = FinishClock::now();
                        FrameTimer finish_emitter_timer(map_state->perf_trace ? &map_state->emitter_frame_ms : nullptr, true);
                        if (emitters && !emitters->finish_frame(*population)) {
                            return core::Result<void>::failure(
                                {.code = "EAWR-VIEWER-UNIT-EMITTERS", .message = emitters->failure(), .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                        }
                        finish_since(finish_start);
                        finish_emitter_timer.finish();
                        if (!effects) {
                            retire_clones();
                            finish_flush.flush();
                            return core::Result<void>::success();
                        }
                        // #80: the frame's shots, hits and explosions, from the snapshots only.
                        finish_start = FinishClock::now();
                        FrameTimer effects_timer(map_state->perf_trace ? &map_state->effects_frame_ms : nullptr);
                        const bool shown = effects_frame();
                        finish_since(finish_start);
                        effects_timer.finish();
                        retire_clones();
                        if (!shown) {
                            return core::Result<void>::failure(
                                {.code = "EAWR-VIEWER-BATTLE-EFFECTS", .message = effects->failure(), .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                        }
                        if (sound && combat_owed) {
                            FrameTimer timer(map_state->perf_trace ? &map_state->audio_ms : nullptr, true);
                            sound->frame_combat(*live_session, effects->take_terminal_sounds());
                        }
                        // #391: the breakoff props' fires and explosions.
                        finish_start = FinishClock::now();
                        FrameTimer debris_timer(map_state->perf_trace ? &map_state->debris_frame_ms : nullptr);
                        if (debris && !debris->effects(input.camera, input.presented_tick)) {
                            return core::Result<void>::failure(
                                {.code = "EAWR-VIEWER-BREAKOFF-PROPS", .message = debris->failure(), .logical_path = {}, .line = {}, .column = {}, .source_id = {}});
                        }
                        finish_since(finish_start);
                        finish_flush.flush();
                        return core::Result<void>::success();
                    };
                    if (pending) {
                        if (on_lane) update.value().finish = std::move(finish_lane);
                        else update.value().finish = std::move(finish);
                        unfinished.armed = false; // the view runs the finish on every exit of its step
                        return update;
                    }
                    if (auto finished = on_lane ? finish_lane() : finish(); !finished) {
                        return core::Result<SpaceLiveUpdate>::failure(finished.error());
                    }
                    return update;
                };
            }
            return core::Result<SpacePopulateResult>::success(std::move(result));
        }} : SpacePopulateHook{};
}

bool MapMode::State::ready_space(Node3D& host, const assets::Map& map,
    const assets::ObjectTypeCatalog& placement_catalog, const std::string& catalog_failure,
    const EnqueueLoadStep& enqueue) {
    State& state = *this;
    state.read_retreat_entry(map); // FS-R07: the marker the retreat cinematic is framed from
    state.minimap_backgrounds.clear();
    state.minimap_background_camera.reset();
    if (!state.options.attract && !state.render_scene_entered) {
        // #6972: the scene is told to the render profile (render_settings); the menu's attract is not a space battle.
        enter_render_scene(RenderScene::space_battle);
        state.render_scene_entered = true;
    }

        if (state.effect_animation_idle()) {
            return state.fail_ready("--eawr-map-effect-animation idle applies only to land maps");
        }
        std::optional<eawr::viewer::MapCameraSource> space_camera_source;
        if (!state.map_camera_config_path.empty() && !(enqueue && state.live_population_prepared)) {
            // P1 #30: the space tactical camera is tactical only. Free flight
            // has no space policy, so its opt-ins are refused explicitly.
            if (state.map_free_selftest || state.map_free_terminal_hold_test
                || state.map_free_terminal_release_test) {
                return state.fail_ready("the space map camera has no free flight: free-camera options are unsupported");
            }
            std::string camera_failure;
            space_camera_source = state.load_map_camera(camera::Mode::space, camera_failure);
            if (!space_camera_source) return state.fail_ready(camera_failure);
        }
        if (state.fog) {
            // Opt-in synthetic space fog: units only from caller-declared XML
            // element types; the sky is never a fog consumer.
            if (const std::string invalid = space_fog::validate_admission(state.space_fog_admit); !invalid.empty()) {
                return state.fail_ready(invalid + "; no space placement classification is inferred");
            }
            if (state.fog_paint_requested || state.fog_inject_input) {
                return state.fail_ready("interactive fog painting and injected fog input are not wired for space maps; "
                               "use --eawr-fog-paint-evidence without --eawr-capture");
            }
        }
        const bool live = !state.live_options.fixture.empty();
        if (state.populate) {
            // P1-11 #32: the default environment view calls the population
            // hook after composing its sky and background placements.
            if (state.fog) return state.fail_ready("--eawr-populate is not composed with space fog, which admits its own units");
            if (!state.space_control.empty()) {
                return state.fail_ready("--eawr-populate takes no --eawr-space-control");
            }
            std::string environment_failure;
            auto space_lighting = SpacePopulation::environment(map, state.environment_choice, environment_failure);
            if (!space_lighting) return state.fail_ready(environment_failure);
            lighting::apply_light_scale(*space_lighting, viewer_light_scale(*state.filesystem));
            if (!state.space_hardpoint_states.empty() && !state.space_place_object) {
                return state.fail_ready("--eawr-space-hardpoint-state requires --eawr-space-place-object");
            }
            if (state.space_place_object) state.space_place_object->hardpoint_states = state.space_hardpoint_states;
            if (state.space_place_object && !state.space_place_at.empty()) {
                return state.fail_ready("--eawr-space-place-at is not composed with --eawr-space-place-object");
            }
            std::vector<std::uint32_t> session_records;
            if (live) {
                if (state.live_population_prepared) {
                    // The preparation steps completed; carry their camera and session into the second pass.
                    session_records = state.live_session->session_records();
                    if (enqueue) space_camera_source = std::move(state.ready_space_camera);
                } else if (enqueue) {
                    // The steps outlive this call, so retain their camera slot until the continuation runs.
                    state.ready_space_camera = std::move(space_camera_source);
                    if (!state.prepare_live_population(host, map, state.ready_space_camera, session_records, &enqueue)) {
                        return false;
                    }
                    enqueue([this, &host, &map, &placement_catalog, &catalog_failure, enqueue]() -> bool {
                        live_population_prepared = true;
                        return ready_space(host, map, placement_catalog, catalog_failure, enqueue);
                    });
                    return true;
                } else if (!state.prepare_live_population(host, map, space_camera_source, session_records, nullptr)) {
                    return false;
                }
            }
            state.space_population = std::make_unique<SpacePopulation>(SpacePopulation::Options{
                .map_sha256 = state.map_hash,
                .catalog = state.catalog ? &*state.catalog : nullptr,
                .mesh_detail = state.mesh_detail,
                .policy = state.policy,
                .shadows = state.shadows,
                .environment = *space_lighting,
                .environment_source = state.environment_choice,
                .animation_frames = state.options.particle_frames,
                .live_clock = state.options.interactive || (state.live_session != nullptr && !state.options.attract),
                .idle_offset = state.idle_offset.value_or(0U),
                .team_colour = [](const scene::Placement& placement) { return placement.team_colour; },
                .player_colours = state.live_session && state.live_session->player_colours(),
                .reject_upload_for_test = state.space_populate_reject_upload_test,
                .reject_upload_model_for_test = state.space_populate_reject_upload_model,
                .debug_ship = state.space_place_object,
                .placed_ships = state.space_place_at,
                .session_records = std::move(session_records),
                .battle_start = state.live_session ? state.live_session->start_data() : nullptr,
                // The composed scene (the debug ship included) and its
                // hardpoint states re-plan the attached effects (#136). In a
                // battle the units move and their emitters are UnitEmitters' (#394):
                // the plan holds the effects of the background objects alone (BP-75,
                // legacy #13548). They never change, so ships that arrive plan nothing again.
                .attached_effects = state.options.map_effects && state.catalog
                    ? std::function<bool(SpacePopulation&)>([&state, host = &host, live, planned = false](SpacePopulation& population) mutable {
                          if (live && std::exchange(planned, true)) return true;
                          return state.sync_space_attached(*host, population);
                      })
                    : std::function<bool(SpacePopulation&)>{},
                // BLD-10: placements, then one final emitter-asset preparation batch.
                .progress = live ? std::function<void(std::size_t, std::size_t)>(
                                       [&state](const std::size_t done, const std::size_t total) {
                                           state.load_report(presentation::ui::load_stage_scene, done,
                                                             state.unit_emitters ? total + 1 : total);
                                       })
                                 : std::function<void(std::size_t, std::size_t)>{},
                .compose_texture_budget_bytes = compose_texture_default_budget_bytes,
                .release_compose_pins = true,
                .attract_texture_plan = state.options.attract.has_value(),
                .texture_prefetch = population_uses_texture_prefetch(live, state.live_options.texture_prefetch),
                .texture_prefetch_solid_state = population_uses_texture_prefetch(live, state.live_options.texture_prefetch)
                    && game_data_volumes_solid_state(ViewerPath::utf8(state.options.game_root), ViewerPath::utf8(state.options.mod_root)),
                .texture_prefetch_readers = state.live_options.texture_prefetch_readers,
                .model_prefetch = population_uses_texture_prefetch(live, state.live_options.texture_prefetch),
                .model_prefetch_solid_state = population_uses_texture_prefetch(live, state.live_options.texture_prefetch)
                    && game_data_volumes_solid_state(ViewerPath::utf8(state.options.game_root), ViewerPath::utf8(state.options.mod_root)),
                .compose_models_ahead = live && state.live_options.ship_models_ahead,
                .share_ship_builds = state.live_options.share_ship_builds,
                .compose_digest = state.live_options.compose_digest,
            });
        } else if (state.space_place_object || !state.space_hardpoint_states.empty()) {
            return state.fail_ready("--eawr-space-place-object requires --eawr-populate");
        } else if (!state.space_place_at.empty()) {
            return state.fail_ready("--eawr-space-place-at requires --eawr-populate");
        } else if (live) {
            return state.fail_ready("--eawr-live-session requires --eawr-populate");
        } else if (state.idle_offset) {
            return state.fail_ready("--eawr-map-idle-offset requires --eawr-populate");
        } else if (state.policy != lighting::Policy::off || state.shadows || state.environment_choice != "default") {
            return state.fail_ready("space map mode composes no lighting without --eawr-populate; the sky adapter is unshaded");
        }
        if (state.populate && state.options.map_effects && state.catalog && !live) {
            scene::VfsAssetCache cache(*state.filesystem);
            scene::BuildInput input;
            input.map = &map;
            input.map_sha256 = state.map_hash;
            input.catalog = &*state.catalog;
            input.access = cache.access();
            state.scene = scene::build(input);
            state.build_attached_plan(cache, state.space_population.get());
            if (!state.attached_animation_failure.empty()) return state.fail_ready(state.attached_animation_failure);
            if (!state.attached_plan.records.empty()) {
                state.particles = std::make_unique<MapParticleProvider>(host, *state.filesystem);
                state.particles->set_drop_unpreparable(true);
                state.particles->set_reject_resource_for_test(state.particle_reject_resource_test);
                if (!state.particles->prepare_attached(state.attached_plan, *state.scene)) {
                    return state.fail_ready("space attached effect preparation failed");
                }
            }
        }
        if (state.space_population) {
            state.space_population->set_attached_effects(state.space_attached_effects());
        }
        // Population compose re-plans over its own scene, which may admit
        // emitters (the debug ship's) this map-only plan has none of.
        const bool attached_effects = state.populate && state.options.map_effects && state.catalog;
        // #6448 J1: a new space view has no post-live camera pass installed yet (MapMode::process installs it).
        state.finalize_camera_installed = false;
        state.space = std::make_unique<SpaceEnvironment>(SpaceEnvironment::Options{
            .map_path = state.options.map_path,
            .map_sha256 = state.map_hash,
            .mesh_detail = state.mesh_detail,
            .semantic_complete = state.semantic_complete,
            .profile = state.profile,
            .layers = state.layers,
            .shaders = state.options.shaders,
            .shader_generation = state.shader_generation,
            .shader_receipt = state.shader_receipt,
            .shader_filesystem = state.shader_generation ? state.filesystem : nullptr,
            .model_prefetch_solid_state = game_data_volumes_solid_state(ViewerPath::utf8(state.options.game_root),
                                                                        ViewerPath::utf8(state.options.mod_root)),
            .overlap_attract_scene = state.options.attract.has_value() && state.live_options.texture_prefetch,
            .report_path = state.options.report_path,
            .capture_path = state.options.capture_path,
            .warmup_frames = state.options.warmup_frames,
            .timed_frames = state.options.timed_frames,
            .real_time_clock = state.options.interactive,
            .clock_hold_ticks = state.options.particle_frames,
            .clock_offset = state.idle_offset.value_or(0U),
            .camera = state.space_camera,
            .sweep = state.space_sweep,
            .saved_camera = state.attract_camera,
            .control = state.space_control,
            .map_camera = std::move(space_camera_source),
            .camera_selftest = state.map_camera_selftest,
            .camera_terminal_baseline_test = state.map_camera_terminal_baseline_test,
            .camera_terminal_hold_test = state.map_camera_terminal_hold_test,
            .camera_terminal_release_test = state.map_camera_terminal_release_test,
            .unlocked_capture_path = state.map_camera_unlocked_capture_path,
            .bloom = state.scene_bloom,
            .bloom_skipped_unlit = state.bloom_skipped_unlit,
            .fog = state.fog ? &*state.fog : nullptr,
            .catalog = state.catalog ? &*state.catalog : nullptr,
            .fog_admit = state.space_fog_admit,
            .fog_paint_evidence = state.fog ? state.fog_paint_evidence : std::filesystem::path{},
            .battle_start = state.live_session ? state.live_session->start_data() : nullptr,
            .radar_background = [&state](const scene::Placement& p, const assets::Model& m,
                                         const assets::Map& map, const FixedCamera& camera) {
                state.collect_minimap_background(p, m, map, camera);
            },
            .populate = state.make_population_hook(),
            .effects = attached_effects ? SpaceEffectsHook{
                .tick = [&state](const FixedCamera& camera, const std::uint32_t tick) {
                    if (!state.particles || !state.particles->has_work()) return true;
                    // A background object that a superweapon has destroyed takes its effects with it.
                    if (state.debris_props) state.particles->stop_attached(state.debris_props->hidden_environment_records());
                    // Sample n is n/30 s. Tactical ticks come from FD-74
                    // admission; standalone captures retain their held sample.
                    const bool admitted = state.live_session && !state.options.attract;
                    const std::uint32_t last = state.options.interactive || admitted
                        ? tick : std::min(tick, state.options.particle_frames - 1U);
                    const auto view = particles::camera_frame_from_render(camera.eye, camera.target, camera.up);
                    return state.particles->advance_to(last, view);
                },
                .follow_lighting = [&state](const GodotRenderer& renderer) {
                    if (state.particles) state.particles->follow_lighting(renderer);
                },
                .release = [&state]() {
                    if (state.particles) state.particles->release();
                },
                .write_report = [&state](std::ostream& output) {
                    if (!state.particles) return;
                    output << "  \"map_particles\": {\"enabled\": true, \"advanced_frames\": "
                        << state.particles->frames() << ", \"clock\": "
                        << json(state.live_session && !state.options.attract ? "admitted"
                            : state.options.interactive ? "live" : "held") << ", \"attached_records\": "
                        << state.attached_plan.records.size()
                        << ", \"aggregate_capacity\": " << state.attached_plan.aggregate_capacity
                        << ", \"allocated_capacity\": " << state.attached_plan.allocated_capacity
                        << ", \"live_rids_after_release\": "
                        << state.particles->live_rids() << ", \"live_resources_after_release\": "
                        << state.particles->live_resources() << ", \"placements\": [";
                    const auto& placed = state.particles->placements();
                    for (std::size_t index = 0; index < placed.size(); ++index) {
                        output << (index ? ", " : "") << "{\"identity\": " << json(placed[index].identity)
                            << ", \"status\": " << json(placed[index].status)
                            << ", \"effect\": " << json(placed[index].logical_path)
                            << ", \"seed\": " << placed[index].seed
                            << ", \"capacity\": " << placed[index].capacity
                            << ", \"particles\": " << placed[index].stats.particles
                            << ", \"particle_hash\": " << placed[index].stats.hash
                            << ", \"origin\": [" << placed[index].frame.origin.x << ", " << placed[index].frame.origin.y
                            << ", " << placed[index].frame.origin.z << "]";
                        // Only a placement that has causes (a dropped effect, a skipped
                        // emitter) lists them, so the usual report keeps its shape.
                        if (!placed[index].causes.empty()) {
                            output << ", \"causes\": [";
                            for (std::size_t cause = 0; cause < placed[index].causes.size(); ++cause)
                                output << (cause ? ", " : "") << json(placed[index].causes[cause]);
                            output << "]";
                        }
                        output << "}";
                    }
                    output << "]},\n";
                },
            } : SpaceEffectsHook{},
            .write_hud_report = [&state](std::ostream& output) {
                FrameDiag::instance().write_files();
                if (state.loading) output << "  \"loading_screen\": " << state.loading->report_json() << ",\n";
                else if (!state.loading_failure.empty())
                    output << "  \"loading_screen\": {\"shown\": false, \"failure\": " << json(state.loading_failure) << "},\n";
                if (state.hud) output << "  \"hud\": " << state.hud->report_json() << ",\n";
                // #5355: the shared battle speed notice as last shown (empty outside multiplayer).
                output << "  \"speed_notice\": " << json(state.speed_notice_text.text()) << ",\n";
                output << "  \"perf_overlay\": " << state.perf_report_json() << ",\n";
                output << "  \"debug_draw\": " << state.debug_draw_json() << ",\n";
                output << "  \"frame_diag\": " << FrameDiag::instance().report_json() << ",\n";
                output << "  \"diag_hub\": " << DiagHubHost::instance().report_json() << ",\n";
                output << "  \"net_perf\": " << state.net_perf_json() << ",\n";
                if (state.live_session) output << "  \"overview_ui\": " << state.overview_report_json() << ",\n";
                if (state.live_session) output << "  \"minimap_outline\": " << state.minimap_outline_report_json() << ",\n";
            },
        });
        if (enqueue) {
            if (live && !state.options.attract && !state.menu_handler) plan_game_menu_prewarm(host);
            enqueue([this, &host, &map, live, enqueue] {
                if (live) load_report(presentation::ui::load_stage_interface, 0, 1);
                if (!build_hud(host, map.context_name, &enqueue)) return fail_ready(failure);
                if (live) enqueue([this] { load_report(presentation::ui::load_stage_interface, 1, 1); return true; });
                return true;
            });
            enqueue([this, &host, &map, &placement_catalog, &catalog_failure, enqueue] {
                const bool ready = space->ready(host, map, *filesystem, placement_catalog,
                    static_cast<bool>(catalog), catalog_failure, enqueue);
                if (!ready) return finish_ready_space(false);
                space_finalize_pending = true;
                return true;
            });
            return true;
        }
        if (live) state.load_report(presentation::ui::load_stage_interface, 0, 1);
        if (!state.build_hud(host, map.context_name)) return state.fail_ready(state.failure);
        if (live) state.load_report(presentation::ui::load_stage_interface, 1, 1);
        const bool ready = state.space->ready(host, map, *state.filesystem, placement_catalog,
            static_cast<bool>(state.catalog), catalog_failure, enqueue);
        return finish_ready_space(ready);
    }

bool MapMode::State::finish_ready_space(const bool ready) {
        State& state = *this;
        // The audio preload must be published before anything can play.
        // A refused or failed load drops the unpublished rest instead of publishing it.
        if (state.battle_audio) {
            if (ready) state.battle_audio->finish_loading();
            else state.battle_audio->cancel_loading();
        }
        if (ready && state.live_session) {
            state.live_session->loading_complete();
            if (state.live_session->phase() == LiveSessionView::Phase::ready && state.battle_audio)
                state.battle_audio->loading_complete();
            // BLD-11: the bar is full and Begin shows; a driven run that began itself just clears it.
            state.load_progress.complete();
            if (state.loading) {
                if (state.live_session->phase() == LiveSessionView::Phase::ready) state.loading->show_ready();
                else state.loading->dismiss();
            }
            state.sync_battle_hud();
        } else if (!ready && state.loading) {
            state.loading->dismiss();
        }
        if (!ready && state.failure.empty()) {
            // The view's own cause (the report carries it too), so the caller can say why.
            state.failure = state.space->failure();
            if (!state.failure.empty()) godot::UtilityFunctions::printerr(viewer_log_text(state.failure));
        }
        // Keep initial-load sharing, then release models without active owners.
        if (ready) TextureCensusJournal::snapshot("pre_trim");
        if (ready && MemoryAttribution::enabled()) {
            const auto stats = scene::VfsAssetCache(*state.filesystem).model_stats();
            MemoryAttribution::load_mark("pre_trim", stats.cache_retained_bytes, stats.capacity.total_bytes());
        }
        if (ready) scene::VfsAssetCache(*state.filesystem).end_model_load(scene::default_model_cache_budget_bytes);
        if (ready && MemoryAttribution::enabled()) {
            const auto stats = scene::VfsAssetCache(*state.filesystem).model_stats();
            MemoryAttribution::load_mark("post_trim", stats.cache_retained_bytes, stats.capacity.total_bytes());
        }
        if (ready) TextureCensusJournal::snapshot("post_trim");
        if (ready) state.release_resolved_xml();
        startup_trace.ready();
        if (ready && state.options.attract) MenuTimeline::mark("attract_load_complete");
        return ready;
    }

// The load leaves every object it read merged in the catalog's cache. What a battle still looks up is made again from the
// definitions (0.02 ms an object); when the battle is left the host makes all of them again on a worker, for the next Start
// (MapMode::resolved_xml_rebuild). The menu's battle keeps them, for the Start that follows.
void MapMode::State::release_resolved_xml() {
    if (!catalog || options.attract) return;
    try {
        resolved_xml_release = std::async(std::launch::async,
            [held = catalog, dropped = &resolved_xml_dropped] { held->release_resolved_objects(dropped); });
    } catch (const std::exception&) {
        catalog->release_resolved_objects(&resolved_xml_dropped); // no thread or no memory: here, behind the loading screen
    }
}

std::function<void(const std::atomic<bool>&)> MapMode::resolved_xml_rebuild() {
    auto& state = *state_;
    if (state.resolved_xml_release.valid()) state.resolved_xml_release.wait();
    // Without shared content the battle loaded a catalog of its own, which no later load reads.
    if (!state.options.content || !state.catalog || state.resolved_xml_dropped.empty()) return {};
    return [catalog = state.catalog, trims = state.catalog->resolved_trims(),
            objects = std::exchange(state.resolved_xml_dropped, {})](const std::atomic<bool>& stop) {
        catalog->remake_resolved_objects(objects, trims, stop);
    };
}

struct XmlRebuild final {
    std::atomic<bool> stop{};
    std::thread worker;
    explicit XmlRebuild(std::function<void(const std::atomic<bool>&)> work)
        : worker([this, remake = std::move(work)] { remake(stop); }) {}
    ~XmlRebuild() {
        stop.store(true);
        worker.join();
    }
    XmlRebuild(const XmlRebuild&) = delete;
    XmlRebuild& operator=(const XmlRebuild&) = delete;
};

void start_xml_rebuild(std::shared_ptr<XmlRebuild>& running, MapMode& left) {
    running.reset();
    try {
        if (auto work = left.resolved_xml_rebuild()) running = std::make_shared<XmlRebuild>(std::move(work));
    } catch (const std::exception&) {
        // No thread or no memory: the next load makes the objects as it asks for them.
    }
}

bool MapMode::State::ready_land_population(const assets::Map& map, std::vector<sim::RenderInstance>& instances,
    sim::AssetId& next_asset, sim::EntityId& next_entity, const std::optional<assets::Vec3f> land_fog_rgb) {
    State& state = *this;
    if (state.populate) {
        if (!state.compose_placements(map, instances, next_asset, next_entity, land_fog_rgb)) {
            return state.fail_ready(state.failure);
        }
    }

    return true;
}

} // namespace eawr::presentation::godot_backend
