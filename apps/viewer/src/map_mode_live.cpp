#include "eawr/core/perf_diag/feed_writer.hpp"
#include "frame_timer.hpp"
#include "bink_child.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "startup_trace.hpp"
#include "gpu_memory_trace.hpp"
#include "battle_content.hpp"
#include "map_mode.hpp"
#include "map_mode_internal.hpp"
#include "galactic/advisor_duration.hpp"
#include "frame_diag.hpp"
#include "debug_id_input.hpp"
#include "perf_movers.hpp"
#include "eawr/presentation/camera/overview.hpp"
#include "eawr/presentation/live/projectiles.hpp"
#include "render_profile_viewport.hpp"
#include "viewer_path.hpp"
#include "land_battle_camera.hpp"
#include "script_fog.hpp"
#include "settings_store.hpp"
#include "key_map_input.hpp"
#include "eawr/presentation/ui/key_map.hpp"
#include "polled_pointer.hpp"
#include "edge_pointer.hpp"
#include "ui/input_routing.hpp"
#include "eawr/core/tick_profile.hpp"

#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/image.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace {

[[nodiscard]] std::uint8_t camera_modifiers(const InputEventWithModifiers& event) {
    std::uint8_t result{};
    if (event.is_shift_pressed()) result |= viewer::camera_input::modifier::shift;
    if (event.is_ctrl_pressed()) result |= viewer::camera_input::modifier::ctrl;
    if (event.is_alt_pressed()) result |= viewer::camera_input::modifier::alt;
    if (event.is_meta_pressed()) result |= viewer::camera_input::modifier::meta;
    return result;
}

[[nodiscard]] std::optional<viewer::camera_input::RawEvent> map_camera_event(
    const Ref<InputEvent>& event) {
    namespace input = viewer::camera_input;
    input::RawEvent raw;
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr())) {
        const Key code = key->get_physical_keycode() != KEY_NONE
            ? key->get_physical_keycode() : key->get_keycode();
        raw.kind = input::RawKind::key;
        raw.code = input::key_code(std::string(OS::get_singleton()->get_keycode_string(code).utf8().get_data()))
            .value_or(0U);
        raw.pressed = key->is_pressed();
        raw.echo = key->is_echo();
        raw.modifiers = camera_modifiers(*key);
        // KM-B2: the unit preview, battle camera and view reset answer to the player's keys, not the bindings file's.
        const auto* saved = ActiveSettings::get();
        static const presentation::ui::PlayerSettings defaults{};
        if (const auto bound = presentation::ui::camera_binding_key(saved ? *saved : defaults, key_map_chord(*key),
                !raw.pressed)) {
            raw.code = bound->empty() ? 0U : input::key_code(*bound).value_or(0U);
            if (!bound->empty()) raw.modifiers = 0;
        }
        return raw;
    }
    if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr())) {
        raw.modifiers = camera_modifiers(*button);
        raw.pressed = button->is_pressed();
        raw.position_x = button->get_position().x;
        raw.position_y = button->get_position().y;
        raw.has_position = true;
        raw.buttons = static_cast<std::uint8_t>(((static_cast<std::int64_t>(button->get_button_mask()) & MOUSE_BUTTON_MASK_LEFT) != 0 ? input::button_bit_left : 0U)
            | ((static_cast<std::int64_t>(button->get_button_mask()) & MOUSE_BUTTON_MASK_RIGHT) != 0 ? input::button_bit_right : 0U));
        raw.has_buttons = true;
        switch (button->get_button_index()) {
        case MOUSE_BUTTON_LEFT: raw.code = input::mouse_code::left; break;
        case MOUSE_BUTTON_RIGHT: raw.code = input::mouse_code::right; break;
        case MOUSE_BUTTON_MIDDLE: raw.code = input::mouse_code::middle; break;
        case MOUSE_BUTTON_WHEEL_UP:
            raw.kind = input::RawKind::mouse_wheel;
            raw.code = input::mouse_code::wheel_up;
            raw.factor = button->get_factor();
            return raw;
        case MOUSE_BUTTON_WHEEL_DOWN:
            raw.kind = input::RawKind::mouse_wheel;
            raw.code = input::mouse_code::wheel_down;
            raw.factor = button->get_factor();
            return raw;
        default: return std::nullopt;
        }
        raw.kind = input::RawKind::mouse_button;
        return raw;
    }
    if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
        raw.kind = input::RawKind::mouse_motion;
        raw.modifiers = camera_modifiers(*motion);
        raw.relative_x = motion->get_relative().x;
        raw.relative_y = motion->get_relative().y;
        raw.position_x = motion->get_position().x;
        raw.position_y = motion->get_position().y;
        raw.has_position = true;
        raw.buttons = static_cast<std::uint8_t>(((static_cast<std::int64_t>(motion->get_button_mask()) & MOUSE_BUTTON_MASK_LEFT) != 0 ? input::button_bit_left : 0U)
            | ((static_cast<std::int64_t>(motion->get_button_mask()) & MOUSE_BUTTON_MASK_RIGHT) != 0 ? input::button_bit_right : 0U));
        raw.has_buttons = true;
        return raw;
    }
    return std::nullopt;
}


} // namespace

void MapMode::story_music(const char* call) {
    if (state_->battle_audio) state_->battle_audio->script_audio({0, call, {}});
}

void MapMode::close_requested() {
    if (state_->space && state_->live_session) state_->space->close();
    if (state_->land_population && state_->live_session) {
        if (state_->battle_audio) state_->battle_audio->cancel_loading();
        state_->live_session->finish();
        state_->status = "land_live_closed";
        static_cast<void>(state_->write_report());
        if (state_->battle_audio) state_->battle_audio->release();
    }
}

void MapMode::State::record_frame_trace(double delta, const core::tick_profile::Recording& ui_recording) {
    State& state = *this;
    // The population the view composes: space's, or the land battle scene (derived from it).
    const SpacePopulation* const population = state.space_population ? state.space_population.get()
        : static_cast<const SpacePopulation*>(state.land_population.get());
    if (state.perf_trace && state.live_session && population) {
        PerfTrace::Frame trace_frame;
        trace_frame.frame_ms = delta * 1000.0;
        const auto& clock = state.live_session->clock_trace();
        trace_frame.clock_newest = clock.newest;
        trace_frame.clock_before = clock.before;
        trace_frame.clock_after = clock.after;
        trace_frame.clock_advance = clock.advance;
        trace_frame.clock_delta = clock.delta;
        trace_frame.clock_rate = clock.rate;
        trace_frame.clock_target_rate = clock.target_rate;
        trace_frame.clock_valid = clock.valid;
        trace_frame.clock_running = clock.running;
        trace_frame.clock_frame_us = clock.frame_us;
        trace_frame.clock_newest_published_us = clock.newest_published_us;
        trace_frame.presented_tick = static_cast<std::uint64_t>(std::max(0.0, state.live_session->presented_tick()));
        trace_frame.units = state.live_session->visible_units().size();
        if (const auto trace_snapshot = state.live_session->snapshot_at(trace_frame.presented_tick)) {
            trace_frame.projectiles = trace_snapshot->projectiles().size();
        }
        if (state.battle_effects) {
            trace_frame.effects = state.battle_effects->live_effects();
            trace_frame.effect_particles = state.battle_effects->particles();
        }
        if (state.unit_emitters) trace_frame.emitter_particles = state.unit_emitters->particles();
        trace_frame.particle_ms = state.particle_ms;
        trace_frame.lane_wall_ms = state.lane_wall_ms;
        trace_frame.lane_start_delay_ms = state.lane_start_delay_ms;
        trace_frame.lane_join_wait_ms = state.lane_join_wait_ms;
        trace_frame.lane_violations = state.lane_violations;
        trace_frame.lane_main_help_ms = state.lane_main_help_ms;
        trace_frame.lane_main_help_tasks = state.lane_main_help_tasks;
        trace_frame.lane_retirement_ms = state.lane_retirement_ms;
        trace_frame.emitter_frame_ms = state.emitter_frame_ms;
        if (state.unit_emitters) trace_frame.emitter_owner_ms = state.unit_emitters->owner_timings();
        if (state.battle_effects) {
            trace_frame.effects_owner_ms = state.battle_effects->owner_timings();
            trace_frame.effects_owner_counts = state.battle_effects->owner_counts();
        }
        trace_frame.effects_frame_ms = state.effects_frame_ms;
        trace_frame.debris_frame_ms = state.debris_frame_ms;
        trace_frame.tick_wait_ms = state.live_session->tick_wait_ms();
        trace_frame.live_frame_ms = state.live_session->live_frame_ms();
        trace_frame.session_tail_ms = state.live_session->session_tail_ms();
        trace_frame.clip_pose_ms = state.live_session->clip_pose_ms();
        if (state.unit_emitters) {
            trace_frame.emitter_prepare_ms = state.unit_emitters->emitter_prepare_ms();
            trace_frame.clone_prepare_ms = state.unit_emitters->clone_prepare_ms();
        }
        if (state.battle_effects) trace_frame.projectile_prepare_ms = state.battle_effects->projectile_prepare_ms();
        trace_frame.particle_work = GodotParticleBackend::frame_work();
        if (state.unit_emitters) trace_frame.emitter_timing = state.unit_emitters->particle_timings();
        if (state.battle_effects) trace_frame.effects_timing = state.battle_effects->particle_timings();
        if (state.debris_props) trace_frame.debris_timing = state.debris_props->particle_timings();
        // Space and land share one writer: where a column has no land source it stays 0, like any off feature.
        if (state.space) {
            trace_frame.submit_ms = state.space->live_submit_ms();
            trace_frame.submit_stages = state.space->live_submit_stages();
            trace_frame.submit_counts = state.space->live_submit_counts();
            trace_frame.translation = state.space->live_translation_counts();
            trace_frame.pieces = state.space->live_submit_pieces();
            trace_frame.sent = state.space->live_submit_sent();
        } else {
            if (state.renderer) trace_frame.translation = state.renderer->translation_work().counters();
            trace_frame.submit_ms = state.land_submit_ms;
            trace_frame.pieces = state.land_submit_pieces;
            trace_frame.sent = state.land_submit_sent;
        }
        trace_frame.bookkeeping_ms = state.live_session->bookkeeping_ms();
        trace_frame.bookkeeping_laps = state.live_session->bookkeeping_laps();
        trace_frame.slots_grown = state.live_session->frame_slots_grown();
        trace_frame.slot_growth_ms = state.live_session->slot_growth_ms();
        trace_frame.launch_preload_fallbacks = state.live_session->preload_fallbacks();
        auto arrivals = state.live_session->trace_arrivals();
        trace_frame.arrivals = arrivals.units;
        trace_frame.arrival_new_types = arrivals.new_types;
        trace_frame.arrival_types = std::move(arrivals.names);
        trace_frame.launch_read_bytes = state.live_session->frame_launch_read_bytes();
        trace_frame.hangar_warm_ms = state.live_session->hangar_warm_ms();
        trace_frame.hangar_warm_slots = state.live_session->hangar_warm_slots();
        trace_frame.hud_ms = state.hud_ms;
        trace_frame.minimap_prepare_ms = state.minimap_prepare_ms;
        trace_frame.minimap_sync_ms = state.minimap_sync_ms;
        trace_frame.hud_laps = state.hud_laps;
        trace_frame.hud_hidden_panel_syncs = state.hidden_panel_syncs;
        trace_frame.audio_ms = state.audio_ms;
        if (state.battle_audio) {
            trace_frame.audio_laps = state.battle_audio->trace_laps();
            trace_frame.audio_counts = state.battle_audio->trace_counts();
            trace_frame.audio_play_ms = state.battle_audio->trace_play_ms();
            trace_frame.audio_digests = state.battle_audio->trace_digests();
        }
        trace_frame.fog_ms = state.fog_ms;
        trace_frame.pose_ms = state.live_session->pose_ms();
        trace_frame.opacity_ms = state.live_session->opacity_ms();
        trace_frame.projectile_observe_ticks_ms = state.live_session->projectile_observe_ticks_ms();
        trace_frame.projectile_observe_final_ms = state.live_session->projectile_observe_final_ms();
        trace_frame.projectile_opacity_ms = state.live_session->projectile_opacity_ms();
        trace_frame.compose_ms = population->compose_ms();
        trace_frame.refresh_ms = population->refresh_ms();
        trace_frame.idle_frame_ms = population->idle_frame_ms();
        trace_frame.idle_sample_ms = population->idle_sample_ms();
        trace_frame.idle_upload_ms = population->idle_upload_ms();
        trace_frame.idle_skin_work = population->idle_skin_work();
        trace_frame.idle_placements = population->idle_placement_count();
        trace_frame.idle_surfaces = population->idle_surface_count();
        trace_frame.idle_uploaded = population->idle_placements_uploaded();
        trace_frame.idle_skipped = population->idle_placements_skipped();
        trace_frame.idle_visited = population->idle_instances_visited();
        trace_frame.idle_disturbed = population->idle_placements_disturbed();
        trace_frame.idle_causes = population->idle_disturbance_causes();

        for (const platform::LiveTickCost& cost : state.live_session->tick_costs_after(state.perf_trace_tick)) {
            state.perf_trace_tick = cost.tick;
            ++trace_frame.ticks;
            trace_frame.tick_ms += cost.total_ms;
            for (const platform::LivePhaseCost& phase : cost.phases) {
                if (PerfTrace::sim_cadence_profile() && phase.name.starts_with("cadence.")) {
                    trace_frame.sim_profile.emplace_back(std::to_string(cost.tick) + "." + phase.name, phase.ms);
                }
                if (PerfTrace::detailed_sim_profile() && phase.name.starts_with("profile.")) {
                    trace_frame.sim_profile.emplace_back(std::to_string(cost.tick) + "." + phase.name, phase.ms);
                }
                if (phase.name == "ai") {
                    trace_frame.ai_ms += phase.ms;
                    trace_frame.ai_worst_ms = std::max(trace_frame.ai_worst_ms, phase.ms);
                } else if (phase.name == "lua") {
                    trace_frame.lua_ms += phase.ms;
                    trace_frame.lua_worst_ms = std::max(trace_frame.lua_worst_ms, phase.ms);
                } else if (phase.name == "world") {
                    trace_frame.world_ms += phase.ms;
                } else if (phase.name == "worker-total") {
                    trace_frame.worker_ms += phase.ms;
                } else if (phase.name == "serial-remainder") {
                    trace_frame.serial_ms += phase.ms;
                } else if (phase.name == "fog") {
                    trace_frame.sim_fog_ms += phase.ms;
                } else if (phase.name == "session-lock") {
                    trace_frame.sim_lock_ms += phase.ms;
                } else if (phase.name == "publish-tail") {
                    trace_frame.sim_publish_ms += phase.ms;
                } else if (phase.name == "pacing-lag") {
                    trace_frame.sim_pacing_lag_ms = std::max(trace_frame.sim_pacing_lag_ms, phase.ms);
                } else if (phase.name == "pacing-discarded-wall") {
                    trace_frame.sim_discarded_wall_ms += phase.ms;
                } else if (phase.name.starts_with("worker.")) {
                    trace_frame.worker_phases.emplace_back(phase.name.substr(7), phase.ms);
                } else if (phase.name.starts_with("serial.")) {
                    // A scope may occur thousands of times per tick. Copy and format each
                    // distinct name once per frame, summing all completed ticks' instances.
                    const auto found = std::find_if(trace_frame.serial_phases.begin(), trace_frame.serial_phases.end(),
                        [&](const auto& entry) { return entry.first == phase.name; });
                    if (found == trace_frame.serial_phases.end()) trace_frame.serial_phases.emplace_back(phase.name, phase.ms);
                    else found->second += phase.ms;
                }
            }
        }
        trace_frame.sim_completed_tick = state.perf_trace_tick;
        trace_frame.presentation_lag_ticks = static_cast<double>(trace_frame.sim_completed_tick)
            - state.live_session->presented_tick();
        for (const auto& phase : ui_recording.costs) {
            if (!phase.name.starts_with("ui.lock.")) continue;
            trace_frame.ui_accessor_lock_wait_ms += phase.ms;
            const auto found = std::find_if(trace_frame.ui_accessor_lock_phases.begin(), trace_frame.ui_accessor_lock_phases.end(),
                [&](const auto& entry) { return entry.first == phase.name; });
            if (found == trace_frame.ui_accessor_lock_phases.end()) trace_frame.ui_accessor_lock_phases.emplace_back(phase.name, phase.ms);
            else found->second += phase.ms;
        }
        if (PerfTrace::movers() > 0) {
            // Report path only: reads poses and snapshots, writes <trace>.movers.csv. Positions are SOURCE (sim) coordinates;
            // the camera is RENDER space (source (x, y) maps to render (x, -y) in the focus call): a projection must convert.
            thread_local std::vector<sim::EntityId> mover_ids;
            thread_local std::set<sim::EntityId> squadron_ids;
            thread_local perf_movers::RowGate gate;
            thread_local long long last_written_tick = -1;
            // Unit type names, looked up once per type (empty names are looked up again until the type table is indexed).
            thread_local std::map<sim::tactical::TypeId, std::string> type_names;
            const auto& frame = state.live_session->battle_frame();
            const auto& battle_end = state.live_session->battle_end();
            const auto rows = gate.step(state.live_session->serial(), frame.number, frame.presented_tick,
                battle_end && battle_end->ended_frame.has_value());
            // Entity ids and types restart per session: forget the followed set, the tick step and the name cache when the live
            // session changes.
            if (rows.new_session) {
                mover_ids.clear();
                squadron_ids.clear();
                type_names.clear();
                last_written_tick = -1;
            }
            const std::uint64_t shown = state.live_session->live_frames();
            // No rows while a failed or ended battle holds its last picture: they would repeat the last positions.
            if (rows.write && frame.previous && frame.latest) {
                const auto camera = state.space ? state.space->live_camera_frame() : std::nullopt;
                // Snapshot instances are ascending by entity id (snapshot.hpp), so one binary search per lookup.
                const auto find = [](const auto& snapshot, sim::EntityId entity) -> const sim::tactical::TacticalInstance* {
                    const auto instances = snapshot.instances();
                    const auto it = std::lower_bound(instances.begin(), instances.end(), entity,
                        [](const sim::tactical::TacticalInstance& instance, sim::EntityId id) { return instance.entity_id < id; });
                    return it != instances.end() && it->entity_id == entity ? &*it : nullptr;
                };
                // Followed only while drawn this frame and present in both snapshots (docked or dead members are not).
                const auto& unit_frames = state.live_session->unit_frames();
                const auto eligible = [&](sim::EntityId entity) {
                    return unit_frames.contains(entity) && find(*frame.previous, entity) && find(*frame.latest, entity);
                };
                const std::size_t want = PerfTrace::movers();
                auto chosen = perf_movers::select<sim::EntityId>(mover_ids, {}, {}, want, eligible);
                if (perf_movers::should_refill(chosen.size(), want, shown)) {
                    std::vector<sim::EntityId> preferred, others;
                    squadron_ids.clear();
                    for (const auto& [squadron, members] : state.live_session->squadron_members()) {
                        static_cast<void>(squadron);
                        preferred.insert(preferred.end(), members.begin(), members.end());
                        squadron_ids.insert(members.begin(), members.end());
                    }
                    others.reserve(unit_frames.size());
                    for (const auto& [entity, unit] : unit_frames) {
                        static_cast<void>(unit);
                        others.push_back(entity);
                    }
                    chosen = perf_movers::select<sim::EntityId>(chosen, preferred, others, want, eligible);
                }
                mover_ids = std::move(chosen);
                const auto fixed = [](const sim::tactical::TacticalInstance& instance, std::size_t axis) {
                    return static_cast<double>(instance.fixed_transform.rows[axis][3].raw()) / static_cast<double>(sim::math::Fixed::scale);
                };
                // The local player's bit in visible_to (the k-th snapshot player), and the arrival frames flown (-1: none).
                // No bit (the local player is not a snapshot player, e.g. an observer) writes -1 in the visible columns.
                const auto local_bit = [&](const auto& snapshot) -> std::optional<std::uint64_t> {
                    const auto players = snapshot.players();
                    const auto it = std::find_if(players.begin(), players.end(),
                        [&](const auto& player) { return player.player_id == state.live_session->local_player(); });
                    if (it == players.end()) return std::nullopt;
                    return std::uint64_t{1} << static_cast<unsigned>(it - players.begin());
                };
                const auto bit_previous = local_bit(*frame.previous), bit_latest = local_bit(*frame.latest);
                const auto visible = [](const sim::tactical::TacticalInstance& instance, const std::optional<std::uint64_t>& bit) {
                    return bit ? ((instance.visible_to & *bit) != 0U ? 1 : 0) : -1;
                };
                const auto arrival = [](const sim::tactical::TacticalInstance& instance) {
                    return instance.arrival ? static_cast<long long>(*instance.arrival) : -1LL;
                };
                const auto to_unit = [](const sim::math::Fixed value) {
                    return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale);
                };
                // Per-frame camera diagnostics, repeated on every row of the frame. The camera columns above are the camera the
                // frame is drawn with: state.space->live_camera_frame() is read here, after the view's process step set it on the
                // renderer (the battlecam pose and the follow focus are applied before that step; the follow focus set at the
                // end of this frame takes effect next frame). camera_input_src is what that pose was aimed at.
                perf_movers::FrameDiagnostics diag;
                const auto viewport = PerfTrace::viewport_size();
                diag.viewport_w = viewport.first;
                diag.viewport_h = viewport.second;
                const bool movie = state.space && state.space->live_camera_movie();
                const auto follow = state.live_session->options().follow;
                const bool following = !movie && follow && !state.followed_projectile;
                diag.mode = movie ? (state.movie_preview ? perf_movers::CameraMode::c_key_preview : perf_movers::CameraMode::battlecam)
                    : following ? perf_movers::CameraMode::follow : perf_movers::CameraMode::free;
                diag.shot_id = state.perf_camera.shot_id;
                diag.shot_type = movie ? state.perf_camera.shot_type : following ? std::string("follow") : std::string();
                diag.shot_elapsed_s = movie ? state.movie_elapsed : 0.0;
                diag.shot_cut = state.perf_camera.shot_cut;
                state.perf_camera.shot_cut = false;
                diag.paused = state.live_session->time().paused();
                const long long latest_tick = static_cast<long long>(frame.latest->completed_tick());
                diag.tick_step = last_written_tick < 0 ? 0 : latest_tick - last_written_tick;
                last_written_tick = latest_tick;
                if (movie && state.movie_preview) {
                    diag.preview_input = state.perf_camera.preview_input;
                    diag.preview_orbit = std::array<double, 3>{state.preview_azimuth, state.preview_elevation, state.preview_distance};
                }
                state.perf_camera.preview_input = {};
                const sim::EntityId subject = movie ? state.movie_subject : following ? *follow : sim::EntityId{};
                if (subject != 0) {
                    diag.subject_entity = subject;
                    diag.camera_input_src = state.perf_camera.input;
                    const auto pose = unit_frames.find(subject);
                    if (pose != unit_frames.end()) {
                        diag.subject_type_name = state.live_session->unit_type_name(pose->second.type);
                        diag.pivot_src = perf_movers::Vec3d{pose->second.position[0], pose->second.position[1], pose->second.position[2]};
                        // The model box middle (not the pivot): the unit's visual centre, for the offset between the two.
                        const auto& visible = state.live_session->visible_units();
                        const auto unit = std::find_if(visible.begin(), visible.end(),
                            [&](const auto& candidate) { return candidate.entity == subject; });
                        std::optional<BattleScene::LiveShipBox> box;
                        if (unit != visible.end() && population) box = population->live_ship_box(unit->ship);
                        if (box) {
                            diag.subject_up_src = perf_movers::Vec3d{to_unit(box->model_to_world.rows[0][2]),
                                to_unit(box->model_to_world.rows[1][2]), to_unit(box->model_to_world.rows[2][2])};
                            perf_movers::Mat3d rotation{};
                            for (std::size_t row = 0; row < 3; ++row)
                                for (std::size_t col = 0; col < 3; ++col) rotation[row][col] = to_unit(box->model_to_world.rows[row][col]);
                            diag.centre_src = perf_movers::bounds_centre_source(*diag.pivot_src, rotation,
                                {box->low[0], box->low[1], box->low[2]}, {box->high[0], box->high[1], box->high[2]});
                        }
                    }
                }
                // #9831: the drawn camera against every hull (oriented model boxes): eye inside a hull, near plane cutting one.
                if (camera && population) {
                    std::vector<perf_movers::ClipBox> clip_boxes;
                    for (const auto& unit : state.live_session->visible_units()) {
                        const auto pose = unit_frames.find(unit.entity);
                        const auto box = population->live_ship_box(unit.ship);
                        if (pose == unit_frames.end() || !box) continue;
                        perf_movers::Mat3d rotation{};
                        for (std::size_t row = 0; row < 3; ++row)
                            for (std::size_t col = 0; col < 3; ++col) rotation[row][col] = to_unit(box->model_to_world.rows[row][col]);
                        const auto& low = box->has_hull ? box->hull_low : box->low;
                        const auto& high = box->has_hull ? box->hull_high : box->high;
                        clip_boxes.push_back(perf_movers::make_clip_box(unit.entity,
                            {pose->second.position[0], pose->second.position[1], pose->second.position[2]}, rotation,
                            {low[0], low[1], low[2]}, {high[0], high[1], high[2]}));
                    }
                    const auto vec = [](const std::array<float, 3>& value) { return perf_movers::Vec3d{value[0], value[1], value[2]}; };
                    const double aspect = viewport.second > 0 ? static_cast<double>(viewport.first) / viewport.second : 16.0 / 9.0;
                    diag.clip = perf_movers::measure_clip(vec(camera->eye), vec(camera->target), vec(camera->up),
                        camera->vertical_fov_degrees, aspect, camera->near_plane, clip_boxes, subject);
                    if (PerfTrace::clip_screenshots() > 0 && diag.clip->near_hits > 0 && diag.shot_id != 0U
                        && state.perf_trace->clip_screenshot_due(diag.shot_id))
                        state.perf_screenshot_pending = state.perf_trace->frames();
                }
                const auto type_name = [&](const sim::tactical::TypeId type) -> const std::string& {
                    auto found = type_names.find(type);
                    if (found == type_names.end() || found->second.empty())
                        found = type_names.insert_or_assign(type, state.live_session->unit_type_name(type)).first;
                    return found->second;
                };
                auto& out = state.perf_trace->movers_output();
                out << std::fixed << std::setprecision(6);
                for (const auto entity : mover_ids) {
                    const auto pose = unit_frames.find(entity);
                    const auto* before = find(*frame.previous, entity);
                    const auto* after = find(*frame.latest, entity);
                    if (pose == unit_frames.end() || !before || !after) continue;
                    out << state.perf_trace->frames() << ',' << std::setprecision(1) << trace_frame.clock_frame_us << std::setprecision(6)
                        << ',' << entity << ',' << after->type_id << ',' << after->owner << ',' << (squadron_ids.contains(entity) ? 1 : 0)
                        << ',' << frame.previous->completed_tick() << ',' << frame.latest->completed_tick() << ',' << frame.alpha
                        << ',' << arrival(*before) << ',' << arrival(*after)
                        << ',' << visible(*before, bit_previous) << ',' << visible(*after, bit_latest)
                        << ',' << pose->second.position[0] << ',' << pose->second.position[1] << ',' << pose->second.position[2];
                    for (std::size_t axis = 0; axis < 3; ++axis) out << ',' << fixed(*before, axis);
                    for (std::size_t axis = 0; axis < 3; ++axis) out << ',' << fixed(*after, axis);
                    if (camera) {
                        out << ",1";
                        for (std::size_t axis = 0; axis < 3; ++axis) out << ',' << camera->eye[axis];
                        for (std::size_t axis = 0; axis < 3; ++axis) out << ',' << camera->target[axis];
                        for (std::size_t axis = 0; axis < 3; ++axis) out << ',' << camera->up[axis];
                        out << ',' << camera->vertical_fov_degrees;
                    } else {
                        out << ",0,nan,nan,nan,nan,nan,nan,nan,nan,nan,nan";
                    }
                    // The unit type's content name and the previous/latest per-sim-frame craft velocity (SOURCE; nan when the unit
                    // has none), then the frame's camera diagnostics (perf_movers::frame_columns).
                    out << ',' << type_name(after->type_id);
                    for (const auto* instance : {before, after}) {
                        for (std::size_t axis = 0; axis < 3; ++axis) {
                            if (!instance->craft_velocity_per_frame) { out << ",nan"; continue; }
                            const auto& v = *instance->craft_velocity_per_frame;
                            out << ',' << to_unit(axis == 0 ? v.x : axis == 1 ? v.y : v.z);
                        }
                    }
                    out << ',';
                    diag.write(out);
                    out << '\n';
                }
            }
        }
        // --eawr-perf-screenshot-frames: this trace frame is drawn after this point; its picture is read back at the start of
        // the next frame (write_perf_screenshot).
        if (state.perf_trace->screenshot_wanted(state.perf_trace->frames())) state.perf_screenshot_pending = state.perf_trace->frames();
        state.perf_trace->frame(trace_frame);
    }
}

void MapMode::State::write_perf_screenshot() {
    if (!perf_trace || !perf_screenshot_pending) return;
    const std::uint64_t frame_number = *perf_screenshot_pending;
    perf_screenshot_pending.reset();
    // At the start of the next frame the root viewport texture holds the frame that was drawn after the request.
    auto* tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
    if (tree == nullptr || tree->get_root() == nullptr) return;
    const Ref<Image> image = tree->get_root()->get_texture()->get_image();
    if (image.is_valid()) image->save_png(String::utf8(perf_trace->screenshot_path(frame_number).c_str()));
}

void MapMode::State::update_attract_camera(const double delta, const std::optional<int>& finished) {
    // BCAM-17 (#8105): the demo battle runs the same movie mode the C/Space battlecam does, requested once the map is up. The
    // retail request fails quietly when nothing is worth watching yet, so a failed or ended shot chain is retried about once a
    // second. Presentation only: nothing here reads or writes the simulation.
    if (!options.attract || finished || !space || !live_session
        || live_session->phase() != LiveSessionView::Phase::running) return;
    if (space->live_camera_movie() || attract_tries.held()) return;
    attract_movie_wait -= delta;
    if (attract_movie_wait > 0.0) return;
    attract_movie_wait = 1.0;
    set_movie_mode(true);
    attract_tries.tried(space->live_camera_movie());
}

bool MapMode::State::finalize_camera() {
    State& state = *this;
    if (!state.space || !state.live_session
        || state.live_session->phase() != LiveSessionView::Phase::running) return false;
    // The battlecam, or the follow focus, now reads the pose this frame's live step composed (#6448 J1).
    // TSW-16: this frame's events are in the battle frame already, so a power-up accepted in this frame's ticks takes the
    // camera before the frame is drawn (the check after the frame step only ends a running shot).
    state.update_tsw_cinematic();
    if (state.retreat_cinematic.active) return state.apply_retreat_pose();
    if (state.tsw_cinematic.active) return state.apply_tsw_pose();
    if (state.story_cinematic.camera.active()) return state.apply_story_pose();
    if (state.arrival_cinematic.active) return state.apply_arrival_pose();
    if (state.space->live_camera_movie()) return state.apply_movie_pose();
    const bool stepped = state.step_player_camera();
    return state.update_follow_camera(std::nullopt) || stepped;
}

bool MapMode::State::step_player_camera() {
    State& state = *this;
    bool moved = false;
    // TT-7 (#9832): the tether camera looks at the first selected unit where this frame drew it.
    if (!state.story_controls_locked && state.battle && state.live_session && state.space) moved = state.battle->update_tether(*state.live_session, *state.space);
    // OPC-20: a script's camera scroll takes its step, after the tether so that it starts from where the camera stands.
    if (state.step_script_scroll()) moved = true;
    return moved;
}

bool MapMode::State::update_follow_camera(const std::optional<int>& finished) {
    State& state = *this;
    bool moved = false;
    // #447 --eawr-live-follow: the next frame looks at the unit where this one drew it.
    if (!finished && state.live_session && state.live_session->options().follow
        && !state.followed_projectile) {
        if (const auto unit = state.live_session->unit_frame(*state.live_session->options().follow)) {
            state.space->live_camera_focus(static_cast<float>(unit->position[0]),
                                           static_cast<float>(unit->position[1]));
            // Trace only: the camera drawn next frame is aimed at this frame's presented position, unless a battlecam shot or the
            // C-key preview drives the camera (advance_movie owns camera_input_src then).
            if (PerfTrace::movers() > 0 && !state.space->live_camera_movie()) state.perf_camera.input = unit->position;
            moved = true;
        }
    }
    // #660 capture-only: BP-61 supplies the same interpolation the missile model uses.
    // Once selected, keep this ID after impact so a later shot cannot jump the camera.
    if (!finished && state.live_session && state.live_session->options().follow_projectile) {
        const auto& follow_frame = state.live_session->battle_frame();
        if (follow_frame.latest) {
            const auto projectiles = follow_frame.latest->projectiles();
            if (!state.followed_projectile) {
                const auto first = std::find_if(projectiles.begin(), projectiles.end(), [&](const auto& shot) {
                    return shot.homing && shot.shooter == *state.live_session->options().follow_projectile;
                });
                if (first != projectiles.end()) state.followed_projectile = first->id;
            }
            if (state.followed_projectile) {
                const auto latest = std::find_if(projectiles.begin(), projectiles.end(), [&](const auto& shot) {
                    return shot.id == *state.followed_projectile;
                });
                if (latest != projectiles.end()) {
                    const sim::tactical::Projectile* previous = nullptr;
                    if (follow_frame.previous) {
                        const auto before = follow_frame.previous->projectiles();
                        const auto found = std::find_if(before.begin(), before.end(), [&](const auto& shot) {
                            return shot.id == latest->id;
                        });
                        if (found != before.end()) previous = &*found;
                    }
                    if (const auto pose = live::interpolate_projectile(previous, *latest, follow_frame.alpha)) {
                        state.space->live_camera_focus(static_cast<float>(pose->position[0]),
                                                       static_cast<float>(pose->position[1]));
                        moved = true;
                    }
                }
            }
        }
    }
    return moved;
}

bool MapMode::State::advance_map_camera(double delta) {
    State& state = *this;
    if (state.map_camera && state.phases.empty() && !state.map_camera_settle_started && !state.story_controls_locked) {
        if (!std::isfinite(delta) || delta < 0.0
            || delta > static_cast<double>(std::numeric_limits<float>::max())) {
            state.failure = "map camera process delta is invalid";
            state.completed = true;
            static_cast<void>(state.write_report());
            return false;
        }
        const std::uint32_t tick = state.frame + 1U;
        const std::uint32_t terminal = state.options.warmup_frames + state.options.timed_frames;
        const bool free_terminal_test = state.map_free_terminal_hold_test
            || state.map_free_terminal_release_test;
        if (free_terminal_test && tick == terminal) {
            if (!state.map_camera->free_active()) {
                state.failure = "free terminal test did not enter free flight";
            } else if (!state.map_camera->adapter().is_held(
                viewer::camera_input::Action::free_move_forward)) {
                state.failure = "free terminal forward input did not reach adapter before ordinary step";
            } else {
                state.map_free_terminal_forward_held_at_step = true;
            }
        }
        const float step_seconds = free_terminal_test && tick == terminal
            ? 0.05F : static_cast<float>(delta);
        if (auto stepped = state.map_camera->step(step_seconds); !stepped) {
            state.failure = core::format_diagnostic(stepped.error());
            state.completed = true;
            static_cast<void>(state.write_report());
            return false;
        }
        state.camera_selftest_tick();
        state.free_selftest_tick();
        if (state.map_camera_terminal_hold_test) {
            if (tick == terminal - 1U) {
                // Drive the bridge directly for the declared final pan step;
                // OS input delivery can otherwise slip past the capture tick.
                if (auto pressed = state.map_camera->handle(viewer::camera_input::RawEvent{
                        .kind = viewer::camera_input::RawKind::key,
                        .code = *viewer::camera_input::key_code("D"),
                        .pressed = true}); !pressed) {
                    state.failure = core::format_diagnostic(pressed.error());
                }
            }
            if (tick == terminal) {
                // Leave the key pressed through the final ordinary interactive frame.
                if (auto moved = state.map_camera->step(0.05F); !moved) {
                    state.failure = core::format_diagnostic(moved.error());
                }
            }
        }
        if (state.map_free_terminal_hold_test || state.map_free_terminal_release_test) {
            if (tick == 1U) inject_map_key(KEY_F, true);
            if (tick == 2U) inject_map_key(KEY_F, false);
            // Godot delivers injected events after this process callback. Press
            // before terminal so its ordinary step consumes the held action.
            if (tick == terminal - 1U) inject_map_key(KEY_W, true);
            if (tick == terminal && state.map_free_terminal_release_test) {
                inject_map_key(KEY_W, false);
            }
        }
        state.camera = render_camera(state.map_camera->frame());
        state.renderer->set_camera(state.camera);
    }
    return true;
}

std::optional<int> MapMode::State::process_comparison_capture() {
    State& state = *this;
    if (!state.phases.empty()) {
        // Comparison phases: the same camera with one setting changed. The
        // renderer reads back the last drawn frame, so a few frames are drawn
        // before each capture is taken.
        State::Phase& phase = state.phases.front();
        if (!phase.started) {
            phase.started = true;
            state.comparison_frames = 0;
            if (phase.apply) phase.apply(state);
            if (state.particles) state.particles->follow_lighting(*state.renderer);
        }
        state.renderer->submit(phase.terrain_only ? state.terrain_snapshot : state.snapshot);
        state.ensure_sky_cube();
        if (state.fog && !state.renderer->fog_status().ready()) {
            state.completed = true;
            state.failure = "fog renderer rejected selected source during comparison capture";
            state.release_particles();
            static_cast<void>(state.write_report());
            return 2;
        }
        if (++state.comparison_frames < 4) return std::nullopt;
        auto capture = state.renderer->capture(state.camera);
        if (!capture) {
            state.completed = true;
            state.failure = core::format_diagnostic(capture.error());
            state.release_particles();
            static_cast<void>(state.write_report());
            return 2;
        }
        state.capture_hashes[phase.name] = hash_bytes(capture.value().png_bytes);
        if (!state.options.capture_path.empty()) {
            // Comparison captures sit next to the main capture, named by phase.
            std::filesystem::path path = state.options.capture_path;
            path.replace_extension(std::filesystem::path("." + phase.name + ".png"));
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            if (output) {
                output.write(reinterpret_cast<const char*>(capture.value().png_bytes.data()),
                    static_cast<std::streamsize>(capture.value().png_bytes.size()));
            }
        }
        state.captures[phase.name] = std::move(capture.value().png_bytes);
        state.note_left_out_casters(phase.name);
        state.phases.pop_front();
        if (!state.phases.empty()) return std::nullopt;
        return state.finish();
    }
    return std::nullopt;
}

std::optional<int> MapMode::State::draw_map_frame(double delta) {
    State& state = *this;
    ++state.frame;
    // The frame's presentation tick: its frame count in a capture, real time
    // at 30 Hz in the live view. A capture holds after its particle frames.
    // Map particles and unit idle clips both run on it (#157, #196).
    const std::uint32_t tick = state.options.interactive
        ? live_idle_tick(state.idle_clock_seconds, delta)
        : std::min(state.frame - 1U, state.options.particle_frames - 1U);
    if (state.particles) state.particles->follow_lighting(*state.renderer);
    if (state.particles && state.particles->has_work()) {
        // Sample n is n/30 s. A capture takes one per frame; the live view
        // takes those its real-time tick is due, as the space view does (#186).
        const auto camera_frame = particles::camera_frame_from_render(
            state.camera.eye, state.camera.target, state.camera.up);
        if (!state.particles->advance_to(tick, camera_frame)) {
            state.completed = true;
            state.release_particles();
            state.failure = "map particle advance failed; identities and causes are in map_particles";
            static_cast<void>(state.write_report());
            return 2;
        }
    }
    state.pose_units(tick);
    // Foliage bends on the same clock (#147).
    state.advance_wind(tick);
    if (state.perf_trace && state.land_population) {
        // The land counterpart of the space view's submit columns (#6475); no clock reads without the trace.
        const std::uint64_t sent_before = state.renderer->submit_work().transforms_sent;
        {
            FrameTimer timer(&state.land_submit_ms, true);
            state.renderer->submit(state.snapshot);
        }
        state.land_submit_sent = state.renderer->submit_work().transforms_sent - sent_before;
        state.land_submit_pieces = state.snapshot ? state.snapshot->instances().size() : 0U;
    } else {
        state.renderer->submit(state.snapshot);
    }
    state.ensure_sky_cube();
    if ((state.fog || state.land_fog) && !state.renderer->fog_status().ready()) {
        state.completed = true;
        const auto fog_status = state.renderer->fog_status();
        state.failure = fog_status.last_rejection
            ? core::format_diagnostic(*fog_status.last_rejection)
            : "fog renderer did not bind the selected source";
        state.release_particles();
        static_cast<void>(state.write_report());
        return 2;
    }
    if (state.fog_conflict_snapshot) {
        // Draw the rejected submit last, before the next readback. A subsequent
        // good submit would otherwise hide a stale texture paired with new UVs.
        state.renderer->submit(state.fog_conflict_snapshot);
        const auto conflict = state.renderer->fog_status();
        if (!conflict.binding_retained || !conflict.last_rejection
            || conflict.last_rejection->code != eawr::presentation::fog::diagnostic_codes::revision_conflict) {
            state.completed = true;
            state.failure = "fog conflict test did not retain the binding on a revision conflict";
            state.release_particles();
            static_cast<void>(state.write_report());
            return 2;
        }
    }
    if (!state.fog_paint_evidence.empty() && (state.frame == 4 || state.frame == 8 || state.frame == 12)) {
        const std::string label = state.frame == 4 ? "source"
            : (state.frame == 8 ? "painted" : "restored");
        auto evidence = state.renderer->capture(state.camera);
        if (!evidence) {
            state.completed = true;
            state.failure = core::format_diagnostic(evidence.error());
            state.release_particles();
            static_cast<void>(state.write_report());
            return 2;
        }
        std::filesystem::path path = state.fog_paint_evidence;
        path.replace_extension(std::filesystem::path("." + label + ".png"));
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(evidence.value().png_bytes.data()),
            static_cast<std::streamsize>(evidence.value().png_bytes.size()));
        if (!output) {
            state.completed = true;
            state.failure = "cannot write fog paint evidence " + ViewerPath::utf8(path);
            state.release_particles();
            static_cast<void>(state.write_report());
            return 2;
        }
        state.fog_paint_hashes[label] = hash_bytes(evidence.value().png_bytes);
        state.fog_paint_uploads[label] = state.renderer->fog_status().cache.uploads;
        state.fog_paint_updates[label] = state.renderer->fog_status().cache.updates;
        if (state.frame == 4) {
            const auto* source = state.fog->source().find(state.fog->team());
            const std::uint32_t x = source->desc().width / 2;
            const std::uint32_t y = source->desc().height / 2;
            const auto current = source->cell(x, y);
            static_cast<void>(state.fog->set_painting(true));
            static_cast<void>(state.fog->paint_cell(x, y, current && *current == 255 ? 0 : 255));
            state.refresh_fog_snapshots();
        } else if (state.frame == 8) {
            static_cast<void>(state.fog->set_painting(false));
            state.refresh_fog_snapshots();
        }
    }
    return std::nullopt;
}

std::optional<int> MapMode::State::capture_map_frame() {
    State& state = *this;
    auto capture = state.renderer->capture(state.camera);
    if (!capture) {
        state.completed = true;
        state.failure = core::format_diagnostic(capture.error());
        state.release_particles();
        static_cast<void>(state.write_report());
        return 2;
    }
    if (state.map_camera) {
        const Ref<Image> image = decode_png(capture.value().png_bytes);
        if (image.is_null() || image->get_width() != static_cast<int32_t>(state.camera.width)
            || image->get_height() != static_cast<int32_t>(state.camera.height)
            || capture.value().width != state.camera.width
            || capture.value().height != state.camera.height) {
            state.completed = true;
            state.failure = "map camera capture dimensions differ from camera identity";
            static_cast<void>(state.write_report());
            return 2;
        }
        if ((state.map_camera_selftest || state.map_free_selftest)
            && !state.options.capture_path.empty()) {
            state.map_camera_resize_active_at_capture =
                state.map_camera_host->get_window()->get_size() != state.map_camera_window_size;
            if (!state.map_camera_resize_active_at_capture) {
                state.completed = true;
                state.failure = "locked capture restored the host window before readback";
                static_cast<void>(state.write_report());
                return 2;
            }
            state.map_camera_host->get_window()->set_size(state.map_camera_window_size);
        }
    } else if (capture.value().width != state.camera.width
        || capture.value().height != state.camera.height) {
        state.completed = true;
        state.failure = "the map capture viewport " + std::to_string(capture.value().width) + "x"
            + std::to_string(capture.value().height) + " disagrees with the fixed camera viewport "
            + std::to_string(state.camera.width) + "x" + std::to_string(state.camera.height);
        state.release_particles();
        static_cast<void>(state.write_report());
        return 2;
    }
    state.capture_hash = hash_bytes(capture.value().png_bytes);
    state.capture_size = {capture.value().width, capture.value().height};
    state.evidence_verified = state.map_camera && state.options.capture_path.empty()
        ? state.verify_unlocked_capture(capture.value()) : state.verify_capture(capture.value());
    if (!state.options.capture_path.empty()) {
        std::error_code error;
        const std::filesystem::path parent = state.options.capture_path.parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, error);
        std::ofstream output(state.options.capture_path, std::ios::binary | std::ios::trunc);
        if (output) {
            output.write(reinterpret_cast<const char*>(capture.value().png_bytes.data()),
                static_cast<std::streamsize>(capture.value().png_bytes.size()));
        }
    }
    if (!state.map_camera_unlocked_capture_path.empty()) {
        std::error_code error;
        const auto parent = state.map_camera_unlocked_capture_path.parent_path();
        if (!parent.empty()) std::filesystem::create_directories(parent, error);
        std::ofstream output(state.map_camera_unlocked_capture_path, std::ios::binary | std::ios::trunc);
        if (output) {
            output.write(reinterpret_cast<const char*>(capture.value().png_bytes.data()),
                static_cast<std::streamsize>(capture.value().png_bytes.size()));
        }
        if (error || !output) {
            state.failure = "cannot write unlocked map camera capture";
            state.completed = true;
            static_cast<void>(state.write_report());
            return 2;
        }
    }
    if (capture.value().png_bytes.empty()) {
        state.completed = true;
        state.failure = "capture is empty";
        state.release_particles();
        static_cast<void>(state.write_report());
        return 2;
    }
    state.capture_hashes["configured"] = state.capture_hash;
    state.captures["configured"] = capture.value().png_bytes;
    state.note_left_out_casters("configured");
    if (state.map_camera && state.options.capture_path.empty()) {
        state.release_particles();
        const bool checks = !state.map_camera_selftest ||
            (state.map_camera_checks.size() == map_camera_selftest_check_count && std::all_of(
                state.map_camera_checks.begin(), state.map_camera_checks.end(),
                [](const auto& entry) { return entry.second; }));
        const bool free_checks = !state.map_free_selftest ||
            (!state.map_free_checks.empty() && std::all_of(
                state.map_free_checks.begin(), state.map_free_checks.end(),
                [](const auto& entry) { return entry.second; }));
        state.completed = true;
        const bool particles_clean = !state.particles || (!state.particles->failed()
            && state.particle_rids_after_release == 0
            && state.particle_resources_after_release == 0);
        state.status = state.evidence_verified && checks && free_checks && particles_clean && state.failure.empty()
            ? ((state.map_camera_selftest || state.map_free_selftest)
                ? "map_camera_selftest_passed" : "map_camera_render_passed")
            : "failed";
        if (!checks && state.failure.empty()) state.failure = "map camera graphical selftest failed";
        if (!free_checks && state.failure.empty()) state.failure = "map free camera graphical selftest failed";
        if (!state.write_report()) return 2;
        return state.status == "failed" ? 2 : 0;
    }
    if (state.fog && state.particles) {
        state.particles->capture_fog_evidence(*state.renderer, *state.fog);
        const auto fog_status = state.renderer->fog_status();
        state.particle_fog_consumers_at_capture = fog_status.external_consumers;
        state.particle_fog_bound_at_capture = fog_status.ready();
    }
    if (state.particles) {
        state.particle_rids_at_capture = state.particles->live_rids();
        state.particle_resources_at_capture = state.particles->live_resources();
    }
    if (state.fog && state.populate && state.terrain_snapshot) {
        // A hidden unit cannot be established from the PNG alone. Verify the
        // configured frame actually submitted every snapshot instance and
        // that each populated asset draws with its attached fog material.
        std::map<sim::EntityId, sim::AssetId> expected;
        std::set<sim::EntityId> terrain_entities;
        for (const auto& instance : state.snapshot->instances()) {
            expected.emplace(instance.entity_id, instance.asset_id);
        }
        for (const auto& instance : state.terrain_snapshot->instances()) {
            terrain_entities.insert(instance.entity_id);
        }
        std::map<sim::EntityId, sim::AssetId> observed;
        for (const auto& entry : state.renderer->submission_evidence()) {
            observed.emplace(entry.entity_id, entry.asset_id);
        }
        const auto consumers = state.renderer->fog_consumers();
        // A shadow mesh is submitted like the rest, but nobody sees it, so it has no fog material.
        std::set<sim::EntityId> shadow_pieces;
        for (const auto& bounds : state.unit_bounds) shadow_pieces.insert(bounds.shadow_pieces.begin(), bounds.shadow_pieces.end());
        bool bound_units = false;
        for (const auto& [entity, asset] : expected) {
            if (terrain_entities.contains(entity) || shadow_pieces.contains(entity)) continue;
            const auto consumer = std::find_if(consumers.begin(), consumers.end(),
                [asset](const auto& value) { return value.asset_id == asset; });
            if (consumer == consumers.end() || !consumer->attached || consumer->surfaces == 0
                || consumer->surfaces_with_fog_material != consumer->surfaces) {
                bound_units = false;
                break;
            }
            bound_units = true;
        }
        state.fog_unit_submissions_verified = bound_units && observed == expected
            && state.renderer->instance_count() == expected.size();
    }

    const bool lit = state.policy != lighting::Policy::off;
    if (state.shadows) {
        state.phases.push_back({"shadows_off", [](State& self) { self.renderer->set_shadows_enabled(false); }, false, false});
    }
    if (lit && !state.fog) {
        state.phases.push_back({"other_policy", [](State& self) {
            GodotRenderer::LightingState other = self.other_lighting;
            other.shadows = false;
            self.renderer->set_lighting(other);
        }, false, false});
    }
    // With idle-clip owners the comparison is always captured, so a final
    // phase in which every owner is empty is verified to change no pixel.
    if (state.particles && (state.particles->has_live() || state.particles->has_owners())) {
        state.phases.push_back({"effects_off", [](State& self) {
            if (self.policy != lighting::Policy::off) self.renderer->set_lighting(self.configured_lighting);
            self.release_particles();
        }, false, false});
    }
    if (state.populate) {
        state.phases.push_back({"terrain_only", [lit](State& self) {
            if (lit) {
                GodotRenderer::LightingState configured = self.configured_lighting;
                configured.shadows = false;
                self.renderer->set_lighting(configured);
            }
        }, true, false});
    }
    if (!state.phases.empty() && state.scene_bloom_applied) {
        state.phases.push_front({"bloom_off", [](State& self) { self.renderer->set_scene_bloom(std::nullopt); },
                                 false, false});
    }
    if (!state.phases.empty()) return std::nullopt;
    return state.finish();
}

std::optional<int> MapMode::process(const double delta) {
    State& state = *state_;
    state.service_game_menu();
    if (state.pointer_host && state.options.interactive && !state.story_controls_locked) {
        const auto focus = input_focus(*state.pointer_host->get_viewport());
        const bool ready = state.live_session && state.live_session->phase() == LiveSessionView::Phase::ready;
        const bool movie = state.space && state.space->live_camera_movie();
        const auto* display = DisplayServer::get_singleton();
        const bool allowed = map_pointer_feed_allowed({focus, state.options.attract.has_value(), ready, movie},
            display && display->window_is_focused(), state.menu_open, state.pointer_blocked);
        // #5990: FoC keeps the pointer where a middle-button drag started. While
        // the adapter holds it, warp back each frame and take no edge sample. Any
        // reason the feed is not allowed (focus, minimize, menu, modal) ends the hold.
        const bool holding = (state.space && state.space->camera_pointer_hold().has_value())
            || (state.map_camera && state.map_camera->pointer_hold().has_value());
        const auto hold_step = viewer::camera_input::hold_step(holding, allowed);
        if (hold_step == viewer::camera_input::HoldStep::release) {
            if (state.space) state.space->camera_pointer_left();
            if (state.map_camera) state.map_camera->pointer_left();
        } else if (hold_step == viewer::camera_input::HoldStep::warp) {
            std::optional<std::array<float, 2>> anchor;
            if (state.space) anchor = state.space->camera_take_pointer_hold_warp();
            else if (state.map_camera) anchor = state.map_camera->take_pointer_hold_warp();
            if (anchor) state.pointer_host->get_viewport()->warp_mouse(Vector2((*anchor)[0], (*anchor)[1]));
        }
        const auto point = allowed ? polled_pointer(*state.pointer_host) : Vector2();
        route_pointer_sample(allowed, point.x, point.y, [&state](const float x, const float y) {
            if (state.space) state.space->camera_sample_pointer(x, y);
            if (state.map_camera) state.map_camera->sample_pointer(x, y);
        }, [&state] {
            if (state.space) state.space->camera_clear_pointer_sample();
            if (state.map_camera) state.map_camera->clear_pointer_sample();
        });
    }
    if (state.live_options.audio_pace && !state.live_options.real_time) {
        // ST-P2: driven audio recordings own their render clock (#474), including
        // rates below the player's 30 FPS floor. Menu/settings changes cannot replace it.
        const double fps = static_cast<double>(sim::tactical::logical_frames_per_second)
            / state.live_options.ticks_per_frame;
        const int cap = std::max(1, static_cast<int>(std::llround(fps)));
        if (Engine::get_singleton()->get_max_fps() != cap) Engine::get_singleton()->set_max_fps(cap);
    } else if (const auto* active = ActiveSettings::get()) {
        update_frame_pacing(active->video, state.options.attract.has_value());
    }
    core::tick_profile::Recording ui_recording;
    std::optional<core::tick_profile::Capture> ui_capture;
    FrameDiag& frame_diag = FrameDiag::instance();
    if (state.perf_trace || frame_diag.enabled()) ui_capture.emplace(ui_recording);
    if (state.perf_trace) state.perf_trace->begin_frame();
    // #8058 P3: frame entry/exit timing and the render-thread sample, off by default (one bool test).
    struct FrameDiagExit final {
        FrameDiag& diag;
        const State& state;
        const core::tick_profile::Recording& recording;
        ~FrameDiagExit() {
            if (!diag.enabled()) return;
            const bool live = state.live_session != nullptr;
            FrameDiag::FightCounts fight;
            bool have_fight = false;
            if (diag.feed_active() && live) {
                // #8058 capture upgrade: what the frame showed (the fight intensity columns of the frame record).
                // Only with a telemetry feed; a few counters and a loop over the snapshot instances.
                const LiveSessionView& session = *state.live_session;
                for (const auto& unit : session.visible_units()) {
                    if (unit.own) ++fight.units;
                    else if (unit.hostile) ++fight.enemy_units;
                }
                if (const auto snapshot = session.snapshot_at(static_cast<std::uint64_t>(std::max(0.0, session.presented_tick())))) {
                    fight.projectiles = static_cast<std::uint32_t>(snapshot->projectiles().size());
                    for (const auto& instance : snapshot->instances())
                        if (instance.presentation_attack_target != sim::EntityId{}) ++fight.attacking;
                }
                if (state.battle_effects) {
                    fight.effects = static_cast<std::uint32_t>(state.battle_effects->live_effects());
                    fight.particles += static_cast<std::uint32_t>(state.battle_effects->particles());
                }
                if (state.unit_emitters) fight.particles += static_cast<std::uint32_t>(state.unit_emitters->particles());
                have_fight = true;
            }
            diag.end_frame(live && state.live_session->frame_stale(), live && state.live_session->phase() == LiveSessionView::Phase::running,
                recording, have_fight ? &fight : nullptr);
        }
    } frame_diag_exit{frame_diag, state, ui_recording};
    frame_diag.begin_frame();
    state.write_perf_screenshot();
    state.hud_ms = 0.0;
    state.minimap_prepare_ms = state.minimap_sync_ms = 0.0;
    state.hud_laps.fill(0.0);
    state.hidden_panel_syncs = 0;
    state.minimap_squadrons.invalidate();
    core::load_profile::Scope first_frame_scope(core::load_profile::Phase::session);
    // BLD-12: the loading screen's Begin button, pressed since the last frame.
    if (state.loading != nullptr && state.live_session && state.live_session->phase() == LiveSessionView::Phase::ready
        && state.loading->take_begin()) {
        state.begin_battle();
    }
    state.sync_net_perf(delta);
    state.sync_perf_overlay();
    state.advance_movie(delta);
    if (state.live_session) {
        for (const auto& request : state.live_session->take_story_presentation_requests()) {
            if (request.kind == platform::LiveStoryPresentationRequest::Kind::lock_controls) {
                state.story_controls_locked = request.locked;
                if (state.space) state.space->camera_user_lock(request.locked);
                if (state.map_camera) state.map_camera->set_user_locked(request.locked);
            } else if (request.kind == platform::LiveStoryPresentationRequest::Kind::story) {
                // WST-48: the battle plot's command-bar movie (the speaker's hologram) plays in the battle HUD's movie slot.
                namespace story = sim::galactic::story;
                if (const auto* movie = std::get_if<story::ConsumerRequest>(&request.event.payload);
                    movie && movie->consumer == story::Consumer::movie) {
                    if (movie->reward_name == "STOP_COMMANDBAR_MOVIE") { if (state.hud) state.hud->stop_story_movie(); }
                    else if (!movie->parameters.empty() && state.hud && state.filesystem)
                        state.hud->play_story_movie(*state.filesystem, movie->parameters.front(),
                            movie->parameters.size() > 1 && movie->parameters[1] == "1", hud_bink_factory(state.options.game_root), hud_bink_note);
                    continue;
                }
                if (!state.battle_story_text) state.battle_story_text = std::make_unique<BattleStoryText>();
                state.battle_story_text->apply(request.event);
            }
        }
        // WST-121: the battle's story speech plays through the battle audio; each line that finishes or cannot start goes back
        // to the session. Without battle audio every line ends at once, as a stream that cannot start does.
        if (state.story_hooks.speech && state.story_hooks.report) {
            const auto speech = state.story_hooks.speech();
            if (speech && state.battle_audio) {
                state.battle_audio->story_speech(speech->queue); // every frame: a refused line is offered again (WST-108)
                for (const auto line : state.battle_audio->take_finished_story_lines()) state.story_hooks.report(speech->conflict, line);
            } else if (speech) {
                for (const auto& line : speech->queue.lines)
                    if (line.line > state.story_speech_reported) {
                        state.story_speech_reported = line.line;
                        state.story_hooks.report(speech->conflict, line.line);
                    }
            }
        }
        // BHR-04..06: a script's radar blip stays on the radar under its name until removed (OPC-11 words: name, x, y, z as
        // raw fixed point, object or "-").
        state.script_blips.advance(delta);
        for (const auto& call : state.live_session->take_presentation_calls()) {
            // OPC-18: a script's highlight marker (words: the object, 1 or 0, the height as raw fixed point).
            if (state.battle && state.battle->script_highlight(call)) continue;
            // OPC-14: valid in a land battle only, whose scene and distance fog are the map renderer's. It keeps the switch
            // when the environment sets its fog again.
            if (const auto fog = viewer::script_fog_flag(call)) {
                if (state.live_options.land && state.renderer) state.renderer->show_distance_fog(*fog);
                continue;
            }
            // WGUI-115: a script's Game_Message is urgent advisor text.
            if (call.name == "Game_Message") {
                if (state.hud && !call.arguments.empty()) state.hud->advisor_message(call.arguments[0]);
                continue;
            }
            state.script_blips.take(call);
        }
    }
    if (state.live_session && state.battle_audio && (!state.live_options.land
        || (state.live_session->phase() != LiveSessionView::Phase::loading
            && state.live_session->phase() != LiveSessionView::Phase::ready))) {
        state.battle_audio->add_script_sound_drops(state.live_session->take_sound_drops());
        for (const auto& call : state.live_session->take_sound_calls()) state.battle_audio->script_audio(call);
    }
    if (state.hud && state.live_session) {
        if (!state.advisor_character_seconds) {
            state.advisor_character_seconds = -1.0; // no popup without a valid GameConstants duration
            if (state.filesystem)
                if (const auto constants = data::load_document(*state.filesystem, "data/xml/gameconstants.xml"))
                    for (const auto& child : constants.value().root.children)
                        if (core::iequals(child.name, "Advisor_Hint_Duration"))
                            state.advisor_character_seconds = viewer::galactic::advisor_hint_duration(child.raw_text).value_or(-1.0);
        }
        if (*state.advisor_character_seconds >= 0 && state.hud->service_advisor(delta, *state.advisor_character_seconds)
            && state.battle_audio) state.battle_audio->advisor_urgent();
    }
    if (state.battle_story_text && state.perf_host && state.hud) {
        auto* hud = state.hud.get();
        if (!state.story_text_colours) {
            state.story_text_colours.emplace();
            if (state.filesystem)
                if (const auto constants = data::load_document(*state.filesystem, "data/xml/gameconstants.xml")) {
                    state.story_text_colours = viewer::galactic::StoryTextColours::load(constants.value().root);
                    state.story_text_reveal_rate = viewer::galactic::text_reveal_rate(constants.value().root);
                }
        }
        BattleStoryText::Frame frame;
        frame.look = hud->story_text_look() ? &*hud->story_text_look() : nullptr;
        frame.objectives = hud->objective_panel_look() ? &*hud->objective_panel_look() : nullptr;
        const auto size = state.perf_host->get_viewport()->get_visible_rect().size;
        frame.space = hud->hud() ? hud->hud()->space()
            : presentation::ui::reference_space({static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)});
        frame.cinematic = hud->letterbox_wanted();
        frame.colours = &*state.story_text_colours;
        frame.reveal_rate = state.story_text_reveal_rate;
        frame.catalog = state.catalog.get();
        state.battle_story_text->service(*state.perf_host, *hud, delta, frame);
        // WGP-212: the holocron shows or hides the objective list, and is disabled while there is none.
        hud->set_story_arc_handler([text = state.battle_story_text.get()] { text->toggle_objectives(); });
        hud->set_story_arc_enabled(state.battle_story_text->has_objectives());
        // WGT-31: once the battle objectives plot lists its objectives, they are the panel (#9404's line stands in without it).
        if (state.options.campaign_objective && state.battle_story_text->has_objectives()) {
            state.options.campaign_objective.reset();
            hud->set_objective({});
        }
        if (state.battle) state.battle->set_holocron_key([text = state.battle_story_text.get()] {
            if (text->has_objectives()) text->toggle_objectives();
        });
    }
    if (state.space) state.space->camera_user_lock(state.story_controls_locked);
    if (state.map_camera) state.map_camera->set_user_locked(state.story_controls_locked);
    // TSC-01..TSC-16, HCB-75: a tactical script's story cinematic camera, letterbox, fades, environment calls and Point_Camera_At,
    // in script order, then this frame's step of the bands and the fade (render time).
    state.apply_story_requests();
    if (state.hud) state.hud->advance_movie_bands(delta);
    if (state.hud) state.hud->advance_script_fade(delta);
    if (state.space) {
        if (!state.finalize_camera_installed) {
            state.finalize_camera_installed = state.space->set_live_finalize_camera(
                [&state] { return state.finalize_camera(); });
        }
        const std::optional<int> finished = state.space->process(delta);
        if (finished && *finished != 0) state.failure = state.space->failure();
        state.update_tsw_cinematic(); // TSW-16: ends a shot that ran out or whose battle left the running phase
        if (state.space->live_camera_movie()
            && (finished || (state.live_session && state.live_session->phase() != LiveSessionView::Phase::running)))
            state.set_movie_mode(false, true);
        if (state.hud && state.hud->command_bar_movie_active() && state.battle_audio && state.live_session)
            state.hud->service_command_bar_movie(state.battle_audio->contains_speech(state.hud->command_bar_movie_speech()),
                state.live_session->time().paused());
        state.update_attract_camera(delta, finished);
        // #82: selection and orders see the frame the view just drew.
        // #848: the overview level the camera just took decides what the battle UI draws this frame.
        if (!finished) state.sync_overview_ui();
        if (!finished && state.battle && state.live_session && state.space_population) {
            FrameTimer timer(state.perf_trace ? &state.hud_ms : nullptr, true);
            state.battle->set_trace_laps(state.hud_lap_slots());
            state.battle->frame(*state.live_session, *state.space_population, *state.space, state.story_controls_locked);
            SumLapTimer lap(state.hud_lap_slots());
            if (gpu_memory_trace.wants_picture()) state.note_battle_picture();
            gpu_memory_trace.at_tick(state.live_session->presented_tick());
            state.sync_debug_draw();
            if (state.hud && state.hud->minimap()) {
                state.hud->minimap()->order_frame(state.live_session->presented_tick() / 30.0);
            }
            state.live_session->placement_preview(state.battle->placing(), state.battle->placement_point());
            state.battle->cursor_frame(*state.live_session, *state.space, delta, !state.options.capture_path.empty());
            lap.mark(hud_trace::cursor);
            state.sync_cards();
            lap.restart(); // sync_cards times its own parts
            state.sync_production();
            lap.mark(hud_trace::production);
            state.sync_minimap();
            if (state.hud) state.hud->refresh_gift_layout();
        }
        state.record_frame_trace(delta, ui_recording);
        state.update_follow_camera(finished);
        return finished;
    }
    if (state.completed || !state.renderer) return std::nullopt;
    if (state.map_camera && !state.failure.empty()) {
        state.completed = true;
        static_cast<void>(state.write_report());
        return 2;
    }
    if (!state.advance_map_camera(delta)) return 2;
    if (state.land_population) {
        const auto result = state.process_land_live(delta, ui_recording);
        if (result && state.battle_audio) state.battle_audio->release();
        return result;
    }
    if (!state.phases.empty()) return state.process_comparison_capture();
    if (const auto failed = state.draw_map_frame(delta)) return failed;
    if (state.frame == state.options.warmup_frames) {
        state.timing_start = std::chrono::steady_clock::now();
        return std::nullopt;
    }
    if (state.frame < state.options.warmup_frames + state.options.timed_frames) {
        return std::nullopt;
    }
    state.timed_seconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - state.timing_start).count();

    if (state.map_camera && !state.map_camera->controller().capture_locked()) {
        const std::uint32_t terminal = state.options.warmup_frames + state.options.timed_frames;
        if (state.map_camera_selftest && state.frame == terminal) {
            auto before = state.renderer->capture(state.camera);
            if (!before) {
                state.failure = core::format_diagnostic(before.error());
                state.completed = true;
                static_cast<void>(state.write_report());
                return 2;
            }
            state.map_camera_terminal_before = std::move(before.value().png_bytes);
        }
        const std::uint32_t last_interactive = terminal + (state.map_camera_selftest ? 3U : 0U);
        if (state.frame < last_interactive) return std::nullopt;
        if (!state.map_camera_settle_started) {
            state.map_camera_settle_started = true;
            state.map_camera_steps_at_freeze = state.map_camera->steps();
            return std::nullopt;
        }
        ++state.map_camera_settle_frames;
        if (state.map_camera_settle_frames < 3U) return std::nullopt;
        if (state.map_camera->steps() != state.map_camera_steps_at_freeze
            || camera_frame(render_camera(state.map_camera->frame())) != camera_frame(state.camera)) {
            state.failure = "map camera changed during terminal settle";
            state.completed = true;
            static_cast<void>(state.write_report());
            return 2;
        }
    }

    return state.capture_map_frame();
}

void MapMode::observe_pointer(const Ref<InputEvent>& event, const presentation::ui::InputFocus pointer_focus) {
    State& state = *state_;
    if (state.battle) state.battle->observe_pointer(event);
    if (state.story_controls_locked) return;
    // #4571: edge scroll reads the pointer position, but a HUD Control with a stopping mouse
    // filter consumes the motion before the world layer (MapMode::input) sees it, so the camera
    // kept the last position from before the cursor entered the HUD and the bottom edge never
    // scrolled. _input runs ahead of the GUI: feed the position alone (zero relative motion, so
    // no drag, rotation or pan is added) to the camera; the world layer still delivers the
    // real motion when the pointer is not over the HUD. The feed obeys the gates the world path
    // applies (modal dialog, demo battle, ready phase, camera movie).
    if (event.is_null()) return;
    const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr());
    if (motion == nullptr) return;
    const bool in_ready_phase = state.live_session && state.live_session->phase() == LiveSessionView::Phase::ready;
    const bool camera_movie = state.space && state.space->live_camera_movie();
    if (!presentation::ui::world_feeds_pointer_position({pointer_focus, state.options.attract.has_value(), in_ready_phase, camera_movie})) return;
    auto raw = map_camera_event(event);
    if (!raw) return;
    raw->relative_x = 0.0F;
    raw->relative_y = 0.0F;
    if (state.space) {
        state.space->camera_event(*raw);
        return;
    }
    if (!state.map_camera) return;
    // The land branch of input(): the saved WASD binding is applied before the event.
    if (const auto* saved = ActiveSettings::get()) {
        if (auto bound = state.map_camera->set_camera_keys(saved->camera_wasd); !bound) {
            state.failure = core::format_diagnostic(bound.error());
            return;
        }
        state.map_camera->set_mouse_options(mouse_options_from(*saved));
    }
    if (auto handled = state.map_camera->handle(*raw); !handled) {
        state.failure = core::format_diagnostic(handled.error());
    }
}

bool MapMode::story_controls_locked() const noexcept { return state_->story_controls_locked; }

bool MapMode::pool_drag_held() const noexcept {
    return state_->battle != nullptr && state_->battle->placing().has_value() && !state_->battle->placement_held();
}

std::optional<bool> MapMode::perf_overlay(const std::optional<bool> shown) {
    State& state = *state_;
    const bool now = state.perf != nullptr && state.perf->shown();
    const bool wanted = shown.value_or(!now);
    state.set_perf_overlay(wanted);
    if (wanted && state.perf == nullptr) return std::nullopt; // no host to draw on
    return state.perf != nullptr && state.perf->shown();
}

bool MapMode::console_multiplayer() const noexcept { return state_->live_session && state_->live_session->multiplayer(); }

// DC-6 viewer attachment (#9035): the skirmish battle as the console sees it. The view lends its facts and takes the
// commands on its order scheduler; this adds the cursor and camera points from the battle input.
struct MapMode::State::ConsoleLink final : presentation::console::BattleLink {
    explicit ConsoleLink(State& state) : state_(state) {}
    bool facts(presentation::console::BattleFacts& out) override {
        if (!state_.live_session || state_.options.attract) return false;
        const auto selection = state_.battle ? std::span<const sim::EntityId>(state_.battle->selection())
                                             : std::span<const sim::EntityId>{};
        if (!state_.live_session->console_facts(out, selection)) return false;
        out.debug_ids = state_.debug_ids_on;
        out.collision = state_.collision_draw;
        out.navmesh = state_.nav_draw.shown;
        if (const auto terrain = state_.live_session->land_terrain())
            for (const auto& layer : terrain->movement_masks()) out.navmesh_layers.push_back(layer.name);
        if (state_.battle) {
            out.cursor = state_.battle->cursor_point();
            out.camera = state_.battle->view_centre_point();
        }
        return true;
    }
    bool submit(std::vector<sim::tactical::PlayerCommand> commands) override {
        return state_.live_session && state_.live_session->console_submit(std::move(commands));
    }
    bool set_speed(const std::uint32_t rate) override { return state_.live_session && state_.live_session->console_speed(rate); }
    bool cheats_used() const override { return state_.live_session && state_.live_session->cheats_used(); }
    bool set_reveal(const bool shown) override {
        if (!state_.live_session) return false;
        state_.live_session->set_local_reveal(shown);
        return true;
    }
    bool set_debug_ids(const bool shown) override {
        state_.debug_ids_on = shown;
        return true;
    }
    bool set_collision_draw(const presentation::console::CollisionDraw& draw) override { return state_.set_collision_draw(draw); }
    std::optional<std::string> set_navmesh_draw(const presentation::console::NavmeshDraw& draw) override { return state_.set_navmesh_draw(draw); }
    std::vector<std::string> take_refusals() override {
        return state_.live_session ? state_.live_session->console_refusals() : std::vector<std::string>{};
    }

private:
    State& state_;
};

presentation::console::BattleLink& MapMode::console_battle() {
    if (!state_->console_link) state_->console_link = std::make_unique<State::ConsoleLink>(*state_);
    return *state_->console_link;
}

void MapMode::input(const Ref<InputEvent>& event) {
    State& state = *state_;
    // MAT-10, WGUI-76: the demo battle's world rejects input; the front end owns the keys.
    if (state.options.attract) return;
    if (state.live_session && state.live_session->multiplayer()
        && lan_escape_aborts(state.live_session->lan_view())) {
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
            key && key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE) {
            state.live_session->quit();
            return;
        }
    }
    if (state.live_session && state.live_session->phase() == LiveSessionView::Phase::ready) {
        // WBF-10: keyboard Begin remains available with the optional HUD disabled.
        // BLD-12: the loading screen also takes Escape as Begin.
        const bool screen = state.loading != nullptr && state.loading->shown();
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
            key != nullptr && key->is_pressed() && !key->is_echo()
            && (key->get_keycode() == KEY_ENTER || key->get_keycode() == KEY_KP_ENTER || key->get_keycode() == KEY_SPACE
                || (screen && key->get_keycode() == KEY_ESCAPE))) {
            if (screen) state.loading->request_begin();
            else state.begin_battle();
        }
        return;
    }
    // #10014: the debug ID viewer's copy chord (Ctrl+Shift+C). Only noted here, never consumed: the label update copies when a unit is
    // hovered and the viewer shows it. A key press, so a ctrl+click keeps its retail meaning (select all of the type on screen).
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr()); pressed != nullptr && debug_id_copy_pressed(*pressed))
        state.debug_id_copy_requested = true;
    // #558: the performance overlay's key, in any run; nothing else sees it.
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr());
        pressed != nullptr && pressed->is_pressed() && !pressed->is_echo() && !pressed->is_shift_pressed()
        && !pressed->is_ctrl_pressed() && !pressed->is_alt_pressed() && !pressed->is_meta_pressed()
        && (pressed->get_physical_keycode() != KEY_NONE ? pressed->get_physical_keycode() : pressed->get_keycode())
            == KEY_F3) {
        state.set_perf_overlay(state.perf == nullptr || !state.perf->shown());
        return;
    }
    // #8058 P6: Shift+F3 writes a perf capture (the last seconds of the telemetry rings) when a telemetry feed is on;
    // without one it does nothing. Never an options entry: a developer chord.
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr());
        pressed != nullptr && pressed->is_pressed() && !pressed->is_echo() && pressed->is_shift_pressed()
        && !pressed->is_ctrl_pressed() && !pressed->is_alt_pressed() && !pressed->is_meta_pressed()
        && (pressed->get_physical_keycode() != KEY_NONE ? pressed->get_physical_keycode() : pressed->get_keycode())
            == KEY_F3) {
        core::perf_diag::FeedWriter::request_capture_active();
        return;
    }
    // Land movement debug overlay (default off): F4 toggles it in a land battle; nothing else sees the key.
    if (const auto* pressed = Object::cast_to<InputEventKey>(event.ptr());
        pressed != nullptr && state.land_overlay != nullptr && pressed->is_pressed() && !pressed->is_echo()
        && !pressed->is_shift_pressed() && !pressed->is_ctrl_pressed() && !pressed->is_alt_pressed()
        && !pressed->is_meta_pressed()
        && (pressed->get_physical_keycode() != KEY_NONE ? pressed->get_physical_keycode() : pressed->get_keycode())
            == KEY_F4) {
        state.land_overlay->set_shown(!state.land_overlay->shown());
        return;
    }
    // WST-122: Escape during a story cinematic goes to the battle's story (its script's Story_Handle_Esc) and opens no menu.
    if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
        key && key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE && state.story_cinematic.camera.active()) {
        if (state.story_hooks.escape) state.story_hooks.escape();
        return;
    }
    // FS-R09, SK-ARR-06: a campaign cinematic takes no world input; its camera is not the player's.
    if (state.cinematic_owns_camera()) return;
    if (state.space) {
        const auto raw = map_camera_event(event);
        if (raw && state.space->preview_key(*raw)) {
            if (!raw->echo) {
                if (raw->pressed) state.preview_key_down = true;
                else if (state.preview_key_down) { state.preview_key_down = false; state.enter_unit_preview(); }
            }
            return;
        }
        if (raw && state.space->battlecam_key(*raw)) {
            if (state.story_controls_locked) return; // HCB-77: the Lua lock gates the battle-camera hotkey.
            if (!raw->echo) {
                if (raw->pressed) state.movie_key_down = true;
                else if (state.movie_key_down) { state.movie_key_down = false; state.set_movie_mode(true); }
            }
            return;
        }
    }
    if (state.space && state.space->live_camera_movie()) {
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && key->is_pressed() && !key->is_echo()) {
            const auto code = key->get_physical_keycode() != KEY_NONE ? key->get_physical_keycode() : key->get_keycode();
            if (code == KEY_ESCAPE) state.set_movie_mode(false);
        }
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr()); key && !key->is_echo()) {
            const auto code = key->get_physical_keycode() != KEY_NONE ? key->get_physical_keycode() : key->get_keycode();
            if (code == KEY_TAB) state.movie_tab_down = key->is_pressed();
        }
        if (const auto* motion = Object::cast_to<InputEventMouseMotion>(event.ptr())) {
            const auto size = state.pointer_host && state.pointer_host->get_viewport()
                ? state.pointer_host->get_viewport()->get_visible_rect().size : Vector2();
            const auto movement = motion->get_relative();
            if (state.movie_preview) {
                // BCAM-19: pointer sensitivity is provisional pending direct measurement.
                state.perf_camera.preview_input[0] += movement.x; // trace only (#9895)
                state.perf_camera.preview_input[1] += movement.y;
                // #9895: the pointer moves the eye by what the player sees, whatever the subject's attitude; one axis per event and
                // the elevation within -80..80 as retail (BCAM-33).
                const auto step = preview_pointer_step(state.preview_rotation, state.preview_azimuth, state.preview_elevation,
                    movement.x, movement.y, state.preview_pointer_plain);
                state.preview_azimuth += step.azimuth;
                state.preview_elevation = preview_clamp_elevation(state.preview_elevation + step.elevation);
                if (!std::isfinite(state.preview_azimuth)) state.preview_azimuth = 0.0F; // never keep a NaN orbit
            } else if (size.x > 0.0F && size.y > 0.0F && (std::abs(movement.x) >= size.x / 20.0F || std::abs(movement.y) >= size.y / 20.0F))
                state.set_movie_mode(false);
        } else if (const auto* button = Object::cast_to<InputEventMouseButton>(event.ptr())) {
            if (state.movie_preview && button->is_pressed()) {
                const auto code = button->get_button_index();
                const float step = preview_wheel_step(state.preview_distance, state.preview_radius);
                const float change = code == MOUSE_BUTTON_WHEEL_UP ? -step : code == MOUSE_BUTTON_WHEEL_DOWN ? step : 0.0F;
                state.preview_distance = preview_distance_clamp(state.preview_distance + change, state.preview_radius, state.preview_extent);
            } else if (!state.movie_preview) state.set_movie_mode(false);
        }
        return; // HCB-11b: Escape is consumed; it never opens a menu or issues an order.
    }
    if (state.hud) state.hud->world_input(event);
    // #9031: the battle's world layer consumes the left and right buttons, so the camera would never see them. With Options >
    // Game's right-button scroll or both-buttons rotate on, it is told of both (the options decide what it does with them).
    if (const auto* side = Object::cast_to<InputEventMouseButton>(event.ptr());
        side && (side->get_button_index() == MOUSE_BUTTON_LEFT || side->get_button_index() == MOUSE_BUTTON_RIGHT)
        && !state.story_controls_locked) {
        const auto* saved = ActiveSettings::get();
        if (saved && (saved->gameplay.right_button_scroll || saved->gameplay.both_buttons_rotate)) {
            if (const auto raw = map_camera_event(event)) {
                if (state.space) {
                    state.space->camera_event(*raw);
                } else if (state.map_camera) {
                    if (auto bound = state.map_camera->set_camera_keys(saved->camera_wasd); !bound) {
                        state.failure = core::format_diagnostic(bound.error());
                        return;
                    }
                    state.map_camera->set_mouse_options(mouse_options_from(*saved));
                    if (auto handled = state.map_camera->handle(*raw); !handled) {
                        state.failure = core::format_diagnostic(handled.error());
                    }
                }
            }
        }
    }
    if (state.space) {
        // #82: the live battle's world layer takes selection and order input ahead of the camera.
        if (state.battle && state.live_session && state.space_population
            && state.battle->input(event, *state.live_session, *state.space_population, *state.space)) {
            state.sync_cards();
            return;
        }
        // MNU-19: Escape that nothing above used (a targeting mode takes it first) opens the in-game menu.
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
            key && key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE
            && state.open_game_menu()) {
            return;
        }
        // The same Godot event translation as the land camera; the space
        // environment ignores it unless its opt-in camera is active.
        if (event.is_valid()) {
            if (const auto raw = map_camera_event(event)) state.space->camera_event(*raw);
        }
        return;
    }
    if (state.land_population && state.battle && state.live_session) {
        LandBattleCamera view(state.camera, state.map_camera.get());
        if (state.battle->input(event, *state.live_session, *state.land_population, view)) return;
        // MNU-19: in a local land skirmish, targeting gets first use of Escape just as in space.
        if (const auto* key = Object::cast_to<InputEventKey>(event.ptr());
            key && key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_ESCAPE
            && !state.options.borrowed_battle && !state.live_session->multiplayer() && state.open_game_menu()) {
            return;
        }
    }
    if (state.map_camera && !state.story_controls_locked && event.is_valid()) {
        if (const auto* saved = ActiveSettings::get()) {
            if (auto bound = state.map_camera->set_camera_keys(saved->camera_wasd); !bound) {
                state.failure = core::format_diagnostic(bound.error());
                return;
            }
            state.map_camera->set_mouse_options(mouse_options_from(*saved));
        }
        if (const auto raw = map_camera_event(event)) {
            if (auto handled = state.map_camera->handle(*raw); !handled) {
                state.failure = core::format_diagnostic(handled.error());
            }
        }
    }
    if (!state.fog || event.is_null() || !state.snapshot) return;
    const auto* key = Object::cast_to<InputEventKey>(event.ptr());
    if (!key || !key->is_pressed() || key->is_echo()) return;
    const Key code = key->get_physical_keycode() != KEY_NONE
        ? key->get_physical_keycode() : key->get_keycode();
    if (state.fog->fixed_capture()) {
        if (code == KEY_F || code == KEY_T || code == KEY_P) ++state.fog_ignored_inputs;
        return;
    }
    if (code == KEY_F) {
        static_cast<void>(state.fog->set_painting(!state.fog->painting()));
        state.refresh_fog_snapshots();
    } else if (code == KEY_T) {
        const auto grids = state.fog->source().grids();
        const auto current = std::find_if(grids.begin(), grids.end(), [&](const auto& grid) {
            return grid.team_id() == state.fog->team();
        });
        if (current != grids.end() && !grids.empty()) {
            const auto next = std::next(current) == grids.end() ? grids.begin() : std::next(current);
            if (state.fog->set_team(next->team_id())) {
                state.renderer->set_fog_team(next->team_id());
                state.refresh_fog_snapshots();
            }
        }
    } else if (code == KEY_P && state.fog->painting()) {
        // A deterministic grid-cell brush avoids inventing terrain picking.
        // Repeated presses alternate one selected source cell between dark and
        // fully visible; the source grid remains immutable.
        const auto* source = state.fog->source().find(state.fog->team());
        if (!source) return;
        const std::uint32_t x = source->desc().width / 2;
        const std::uint32_t y = source->desc().height / 2;
        const auto current = state.fog->effective().find(state.fog->team())->cell(x, y);
        const std::uint8_t next = current && *current == 255 ? 0 : 255;
        if (state.fog->paint_cell(x, y, next)) state.refresh_fog_snapshots();
    }
}

double MapMode::attract_presented_tick() const {
    return state_->live_session ? state_->live_session->presented_tick() : 0.0;
}

MapMode::AttractStatus MapMode::attract_status() {
    State& state = *state_;
    AttractStatus status;
    status.hud = state.hud != nullptr;
    status.battle_input = state.battle != nullptr;
    status.camera_updates = state.attract_camera_updates;
    status.camera_first_eye = state.attract_first_eye;
    if (state.attract_motion) status.camera_eye = state.attract_camera_updates
        ? state.attract_last_eye : state.attract_motion->pose().eye;
    if (state.battle_audio) {
        const BattleAudio::AttractSilence silence = state.battle_audio->attract_silenced();
        status.speech_refused = silence.refused;
        status.speech_queued = silence.queued;
        status.speech_started = silence.started;
        status.sfx_3d_refused = silence.sfx_3d_refused;
        status.sfx_3d_started = silence.sfx_3d_started;
        status.audio_events_refused = silence.events_refused;
        status.audio_events_admitted = silence.events_admitted;
        status.audio_events_started = silence.events_started;
        status.audio_deaths_2d_refused = silence.deaths_2d_refused;
        status.audio_sample_loads = silence.sample_loads;
    }
    if (!state.live_session) return status;
    status.live = true;
    status.paused = state.live_session->time().paused();
    const double presented = state.live_session->presented_tick();
    const auto snapshot = state.live_session->snapshot_at(static_cast<std::uint64_t>(std::max(0.0, presented)));
    if (!snapshot) return status;
    status.latest_tick = snapshot->completed_tick();
    const bool first = state.attract_baseline.empty();
    std::set<sim::EntityId> present;
    for (const sim::tactical::TacticalInstance& instance : snapshot->instances()) {
        const auto& rows = instance.fixed_transform.rows;
        State::AttractSample sample;
        sample.position = {rows[0][3].raw(), rows[1][3].raw(), rows[2][3].raw()};
        sample.hull = instance.durability ? instance.durability->hull.raw() : 0;
        present.insert(instance.entity_id);
        if (first) {
            state.attract_baseline.emplace(instance.entity_id, sample);
            continue;
        }
        const auto base = state.attract_baseline.find(instance.entity_id);
        if (base == state.attract_baseline.end()) {
            ++status.joined;
            continue;
        }
        if (base->second.position != sample.position) ++status.moved;
        if (instance.durability && sample.hull < base->second.hull) ++status.damaged;
    }
    status.units = state.attract_baseline.size();
    status.alive = present.size();
    if (!first) {
        for (const auto& [entity, sample] : state.attract_baseline) {
            if (!present.contains(entity)) ++status.lost;
        }
    }
    return status;
}

void MapMode::set_attract_paused(const bool paused) {
    LiveSessionView* live = state_->live_session.get();
    if (live == nullptr) return;
    if (paused && !live->time().paused()) live->press_pause();
    else if (!paused && live->time().paused()) live->resume();
}

void MapMode::focus(const bool focused) {
    if (!focused && state_->arrival_cinematic.active) ++state_->arrival_cinematic.focus_losses;
    if (state_->battle && !focused) state_->battle->cancel();
    if (state_->space) {
        state_->space->camera_focus(focused);
        return;
    }
    if (!state_->map_camera) return;
    ++state_->map_camera_focus_notifications;
    state_->map_camera->set_focus(focused);
}

bool MapMode::pointer_confine_allowed(const bool allow_movie) const {
    const State& state = *state_;
    return state.options.interactive && !state.options.attract && !state.menu_open && !state.pointer_blocked && !state.completed
        && !(state.live_session && state.live_session->phase() == LiveSessionView::Phase::ready)
        && (allow_movie || !(state.space && state.space->live_camera_movie()));
}

bool MapMode::test_battle_input_live() const {
    const State& state = *state_;
    return state.live_session && state.live_session->phase() == LiveSessionView::Phase::running
        && !state.cinematic_owns_camera() && !state.options.attract;
}

void MapMode::set_pointer_blocked(const bool blocked) { state_->pointer_blocked = blocked; }

bool MapMode::pointer_left() {
    const bool selecting = state_->battle && state_->battle->pointer_left();
    if (state_->space) state_->space->camera_pointer_left();
    if (state_->map_camera) state_->map_camera->pointer_left();
    return selecting;
}

void MapMode::viewport_changed(const float width, const float height) {
    if (state_->loading != nullptr) state_->loading->viewport_changed(width, height);
    if (state_->space) {
        state_->space->camera_viewport(width, height);
        return;
    }
    if (!state_->map_camera) return;
    ++state_->map_camera_resize_notifications;
    if (state_->map_camera_settle_started) return;
    if (auto resized = state_->map_camera->set_viewport(width, height); !resized) {
        state_->failure = core::format_diagnostic(resized.error());
    } else {
        // Picking may run before the next process callback after a resize.
        state_->camera = render_camera(state_->map_camera->frame());
        if (state_->renderer) state_->renderer->set_camera(state_->camera);
    }
}

} // namespace eawr::presentation::godot_backend
