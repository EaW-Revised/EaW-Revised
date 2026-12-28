#include <godot_cpp/variant/utility_functions.hpp>
#include "perf_movers.hpp"
#include "perf_trace.hpp"
#include "particle_merge.hpp"
#include "particle_workers.hpp"
#include "startup_trace.hpp"
#include "eawr/presentation/render_categories.hpp"
#include "eawr/presentation/render_churn.hpp"
#include "eawr/presentation/render_sync.hpp"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/performance.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/string.hpp>

#include <bit>
#include <iomanip>
#include <string>
#include <span>

using namespace godot;

namespace eawr::presentation::godot_backend {

bool PerfTrace::fine_particle_timings_{};
bool PerfTrace::particle_batch_census_{};
bool PerfTrace::render_timing_{true};
bool PerfTrace::render_timing_sync_{};
PerfTrace::RenderTimes PerfTrace::render_times_{};
bool PerfTrace::detailed_sim_profile_{};
bool PerfTrace::sim_cadence_profile_{};
std::size_t PerfTrace::movers_{};
std::vector<std::uint64_t> PerfTrace::screenshot_frames_{};
std::size_t PerfTrace::clip_screenshots_{};

std::optional<std::string> PerfTrace::parse(const PackedStringArray& arguments, std::string& error) {
    fine_particle_timings_=false;
    particle_batch_census_=false;
    detailed_sim_profile_=false;
    sim_cadence_profile_=false;
    movers_=0;
    screenshot_frames_.clear();
    clip_screenshots_=0;
    render_timing_=true;
    render_timing_sync_=false;
    particles::EffectRegistry::set_stream_bucketing_default(true);
    particles::EffectRegistry::set_clean_present_default(true);
    GodotParticleBackend::set_merge_additive_default(true);
    GodotParticleBackend::set_instanced_default(true);
    for (int64_t index = 0; index < arguments.size(); ++index) {
        if (String(arguments[index]) == String("--eawr-sim-phase-profile")) detailed_sim_profile_=true;
        if (String(arguments[index]) == String("--eawr-sim-cadence-profile")) sim_cadence_profile_=true;
        if (String(arguments[index]) == String("--eawr-perf-movers")) {
            // Report path only: the count of followed movers, clamped to perf_movers::max_movers; a missing or non-numeric
            // value leaves the movers trace off and says so.
            if (index + 1 >= arguments.size() || !String(arguments[index + 1]).is_valid_int() || String(arguments[index + 1]).to_int() < 0) {
                godot::UtilityFunctions::print("EAWR --eawr-perf-movers expects a count of 0 or more; the movers trace stays off");
            } else {
                const auto requested = String(arguments[index + 1]).to_int();
                movers_ = perf_movers::clamp_count(requested);
                if (requested > static_cast<int64_t>(perf_movers::max_movers))
                    godot::UtilityFunctions::print("EAWR --eawr-perf-movers clamped to ", static_cast<int64_t>(perf_movers::max_movers));
            }
        }
        if (String(arguments[index]) == String("--eawr-perf-screenshot-frames")) {
            // Report path only: the trace frames whose picture is written beside the trace (a bad list leaves it off and says so).
            std::string list_error;
            const auto frames = index + 1 < arguments.size()
                ? perf_movers::parse_screenshot_frames(String(arguments[index + 1]).utf8().get_data(), list_error)
                : std::optional<std::vector<std::uint64_t>>{};
            if (frames) screenshot_frames_ = *frames;
            else godot::UtilityFunctions::print(list_error.empty()
                ? String("EAWR --eawr-perf-screenshot-frames expects trace frame numbers a,b,c; no screenshots")
                : String("EAWR ") + String::utf8(list_error.c_str()) + String("; no screenshots"));
        }
        if (String(arguments[index]) == String("--eawr-perf-screenshot-clips")) {
            // Report path only (#9831): a picture of the first clipped frame of up to N camera shots; needs --eawr-perf-movers.
            if (index + 1 >= arguments.size() || !String(arguments[index + 1]).is_valid_int() || String(arguments[index + 1]).to_int() < 0) {
                godot::UtilityFunctions::print("EAWR --eawr-perf-screenshot-clips expects a count of 0 or more; no clip pictures");
            } else {
                clip_screenshots_ = static_cast<std::size_t>(std::min<int64_t>(String(arguments[index + 1]).to_int(), 32));
            }
        }
        if (String(arguments[index]) == String("--eawr-particle-fine-timings")) fine_particle_timings_=true;
        if (String(arguments[index]) == String("--eawr-particle-batch-census")) particle_batch_census_=true;
        if (String(arguments[index]) == String("--eawr-particle-merge-additive")) {
            const std::string next = index + 1 < arguments.size() ? String(arguments[index + 1]).utf8().get_data() : std::string{};
            GodotParticleBackend::set_merge_additive_default(detail::merge_additive_from_argument(next));
        }
        // `--eawr-particle-instanced [on|off]`: instanced additive particles are on by default; only the value "off"
        // turns them off (the same reading as --eawr-particle-merge-additive).
        if (String(arguments[index]) == String("--eawr-particle-instanced")) {
            const std::string next = index + 1 < arguments.size() ? String(arguments[index + 1]).utf8().get_data() : std::string{};
            GodotParticleBackend::set_instanced_default(detail::merge_additive_from_argument(next));
        }
        if (String(arguments[index]) == String("--eawr-perf-no-render-timing")) render_timing_=false;
        if (String(arguments[index]) == String("--eawr-perf-render-timing-sync")) render_timing_sync_=true;
        if (String(arguments[index]) == String("--eawr-particle-no-clean-present"))
            particles::EffectRegistry::set_clean_present_default(false);
        if (String(arguments[index]) == String("--eawr-particle-stream-reference"))
            particles::EffectRegistry::set_stream_bucketing_default(false);
    }
    GodotParticleBackend::set_batch_census(particle_batch_census_);
    for (int64_t index = 0; index < arguments.size(); ++index) {
        if (String(arguments[index]) != String("--eawr-perf-trace")) continue;
        if (index + 1 >= arguments.size()) {
            error = "missing value for --eawr-perf-trace";
            return std::nullopt;
        }
        return std::string(String(arguments[index + 1]).utf8().get_data());
    }
    if (!screenshot_frames_.empty()) {
        godot::UtilityFunctions::print("EAWR --eawr-perf-screenshot-frames needs --eawr-perf-trace; no screenshots");
        screenshot_frames_.clear();
    }
    if (movers_ > 0) {
        godot::UtilityFunctions::print("EAWR --eawr-perf-movers needs --eawr-perf-trace; no movers file");
        movers_ = 0;
    }
    return std::nullopt;
}

bool PerfTrace::open(const std::string& path, std::string& error) {
    startup_trace.trace_path(path);
    path_ = path;
    output_.open(path, std::ios::binary | std::ios::trunc);
    if (!output_) {
        error = "--eawr-perf-trace: cannot write " + path;
        return false;
    }
    if (movers_ > 0) {
        movers_output_.open(path + ".movers.csv", std::ios::binary | std::ios::trunc);
        if (!movers_output_) {
            error = "--eawr-perf-movers: cannot write " + path + ".movers.csv";
            return false;
        }
        // The column list and its meaning live in perf_movers.hpp (base_columns, row_columns, frame_columns).
        movers_output_ << perf_movers::base_columns << ',' << perf_movers::row_columns << ',' << perf_movers::frame_columns << '\n';
    }
    auto* tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
    if (tree != nullptr && tree->get_root() != nullptr) {
        viewport_ = tree->get_root()->get_viewport_rid();
        if (render_timing_) RenderingServer::get_singleton()->viewport_set_measure_render_time(viewport_, true);
    }
    render_times_.valid.store(false, std::memory_order_relaxed);
    output_ << "frame,frame_ms,process_ms,render_cpu_ms,render_gpu_ms,draw_calls,objects,primitives,tick,units,"
               "projectiles,effects,effect_particles,emitter_particles,particle_ms,ticks,tick_ms,submit_ms,pieces,sent,bookkeeping_ms,hud_ms,audio_ms,fog_ms,pose_ms,compose_ms,refresh_ms,opacity_ms,"
               "ai_ms,ai_worst_ms,lua_ms,lua_worst_ms,particle_streams,particle_uploads,particle_replacements,particle_conversion_ms,particle_submission_ms,emitter_prepare_ms,projectile_prepare_ms,clone_prepare_ms,wall_frame_ms,viewer_main_ms,outside_viewer_ms,render_setup_cpu_ms,tick_wait_ms,live_frame_ms,session_tail_ms,clip_pose_ms,emitter_frame_ms,effects_frame_ms,debris_frame_ms,idle_frame_ms,idle_sample_ms,idle_upload_ms,particle_groups,particle_visible_groups,particle_prepared_groups,particle_stepped_groups,emitter_spawn_cpu_ms,emitter_spawn_backend_ms,emitter_scalar_step_ms,emitter_scalar_build_ms,emitter_batch_step_cpu_ms,emitter_batch_build_cpu_ms,emitter_executor_ms,emitter_executor_wait_dispatch_ms,emitter_commit_ms,effects_spawn_cpu_ms,effects_spawn_backend_ms,effects_scalar_step_ms,effects_scalar_build_ms,effects_batch_step_cpu_ms,effects_batch_build_cpu_ms,effects_executor_ms,effects_executor_wait_dispatch_ms,effects_commit_ms,debris_spawn_cpu_ms,debris_spawn_backend_ms,debris_scalar_step_ms,debris_scalar_build_ms,debris_batch_step_cpu_ms,debris_batch_build_cpu_ms,debris_executor_ms,debris_executor_wait_dispatch_ms,debris_commit_ms,world_ms,worker_ms,serial_ms,sim_fog_ms,worker_phases,vsync_mode,engine_max_fps,sim_lock_ms,sim_publish_ms,particle_main_emission_ms,particle_main_update_ms,particle_main_sort_ms,particle_main_stream_ms,particle_main_packing_ms,particle_worker_emission_ms,particle_worker_update_ms,particle_worker_sort_ms,particle_worker_stream_ms,particle_worker_packing_ms,idle_placements,idle_surfaces,skin_validations,skin_builds,skin_bindings,skin_palette_uploads,skin_billboard_uploads,skin_bone_uploads,skin_validation_ms,skin_build_ms,skin_upload_ms,skin_binding_ms,serial_phases"
               ",emitter_owner_setup_ms,emitter_owner_fading_ms,emitter_owner_catchup_ms,emitter_owner_update_ms,emitter_owner_place_ms,emitter_owner_brightness_ms,emitter_owner_registry_ms,emitter_owner_finish_ms,clone_retire_ms"
               ",effects_owner_setup_ms,effects_owner_lookup_ms,effects_owner_abilities_ms,effects_owner_contacts_ms,effects_owner_events_ms,effects_owner_projectiles_ms,effects_owner_advance_ms,effects_owner_finish_ms,effects_shield_cast_ms"
               ",effects_combat_events,effects_hit_events,effects_lifecycle_events,particle_retirement_ms"
               ",sim_completed_tick,presentation_lag_ticks,sim_pacing_lag_ms,sim_discarded_wall_ms,ui_accessor_lock_wait_ms,ui_accessor_lock_phases,clock_valid,clock_newest,clock_before,clock_after,clock_advance,clock_delta,clock_rate,clock_target_rate,clock_running,clock_frame_us,clock_newest_published_us"
               ",render_counters_enabled,render_counter_frame,render_counter_ms,visible_draws,shadow_draws,canvas_draws";
    for (const auto name : std::span{render_categories::names}.first(static_cast<std::size_t>(render_categories::Role::debris)))
        for (const auto metric : {"submitted", "retained", "eligible_casters", "retained_surfaces"})
            output_ << ',' << name << '_' << metric;
    output_ << ",particle_bounds_attempted,particle_bounds_sent,particle_bounds_skipped"
               ",particle_visibility_attempted,particle_visibility_sent,particle_visibility_skipped";
    for (const auto name : std::span{render_categories::names}.subspan(static_cast<std::size_t>(render_categories::Role::debris)))
        for (const auto metric : {"submitted", "retained", "eligible_casters", "retained_surfaces"})
            output_ << ',' << name << '_' << metric;
    render_churn::write_csv_header(output_);
    output_ << ",slots_grown,slot_growth_ms,launch_preload_fallbacks,launch_read_bytes,hangar_warm_ms,hangar_warm_slots,report_query_ms,report_nonquery_ms,report_render_query_ms,report_performance_query_ms,report_setup_query_ms,report_display_query_ms,sim_profile,lane_wall_ms,lane_start_delay_ms,lane_join_wait_ms,lane_violations"
               ",lane_main_help_ms,lane_main_help_tasks,lane_retirement_ms,retire_destroys,retire_destroys_reused"
               ",retire_suspends,retire_suspends_terminal"
               ",particle_draws_created,particle_draws_filled,particle_draws_reused,particle_group_draws_created"
               ",idle_placements_uploaded,idle_placements_skipped,idle_instances_visited,idle_placements_disturbed"
               ",idle_why_missing,idle_why_bind_failed,idle_why_asset,idle_why_billboard,idle_why_other_bind,idle_why_cleared,idle_why_copied,idle_why_removed,idle_why_replaced";
    if (render_categories::fighter_experiment()) {
        output_ << ",fighter_idle_samples,fighter_clip_samples,fighter_sample_cpu_ms,fighter_palette_cpu_ms"
                   ",fighter_binding_cpu_ms,fighter_bindings,fighter_unit_emitters,fighter_particle_emitters"
                   ",fighter_units,fighter_hull_surfaces,fighter_attachment_surfaces,fighter_effect_surfaces"
                   ",fighter_requested_casters,fighter_impostor_candidates,fighter_impostor_quads";
    }
    if (particle_batch_census_) {
        output_ << ",census_streams,census_vertices,census_identical_streams"
                   ",census_additive_streams,census_alpha_streams,census_other_streams"
                   ",census_additive_keys,census_alpha_keys,census_other_keys"
                   ",merged_groups,merged_streams,merged_vertices,merged_replacements,merge_flush_ms"
                   ",instanced_groups,instanced_emitters,instanced_rows,instanced_flush_ms"
                   ",instanced_uploads,instanced_upload_rows";
    }
    for (const char* name : audio_trace::lap_names) output_ << ',' << name;
    for (const char* name : audio_trace::count_names) output_ << ',' << name;
    output_ << ',' << audio_trace::play_ms_name;
    for (const char* name : audio_trace::digest_names) output_ << ',' << name;
    output_ << ",projectile_observe_ticks_ms,projectile_observe_final_ms,projectile_opacity_ms";
    render_sync::write_csv_header(output_);
    output_ << ",pipelines_canvas,pipelines_mesh,pipelines_surface,pipelines_draw,pipelines_specialization"
               ",arrivals,arrival_new_types,arrival_types";
    // Frames since the render_cpu_ms / render_gpu_ms read was queued (written as 0 with --eawr-perf-render-timing-sync; empty
    // when nothing was read yet or render timing is off). Not the age of the times: they belong to an earlier drawn frame.
    output_ << ",render_timing_lag_frames";
    for (const char* name : bookkeeping_trace::names) output_ << ',' << name;
    output_ << ",submit_snapshot_ms,submit_plan_ms,submit_instances_ms,submit_tail_ms,submit_transform_calls_ms,submit_order_rebuilds,submit_order_sorts,submit_sweeps"
               ",submit_sweep_ms,submit_batch_ms,submit_fog_ms,submit_index_rebuilt"
               ",minimap_prepare_ms,minimap_sync_ms";
    for (const char* name : hud_trace::names) output_ << ',' << name;
    output_ << ",hud_hidden_panel_syncs";
    for (const char* name : translation_trace_names) output_ << ',' << name;
    output_ << '\n';
    return true;
}

void PerfTrace::render_thread_sample(const std::int64_t frame, const RID viewport) {
    auto* server = RenderingServer::get_singleton();
    const auto cpu = static_cast<float>(server->viewport_get_measured_render_time_cpu(viewport));
    const auto gpu = static_cast<float>(server->viewport_get_measured_render_time_gpu(viewport));
    RenderTimes& slot = render_times_;
    const std::uint32_t sequence = slot.sequence.load(std::memory_order_relaxed);
    slot.sequence.store(sequence + 1U, std::memory_order_relaxed);  // odd: a write is in progress
    std::atomic_thread_fence(std::memory_order_release);
    slot.frame.store(static_cast<std::uint64_t>(frame), std::memory_order_relaxed);
    slot.cpu_bits.store(std::bit_cast<std::uint32_t>(cpu), std::memory_order_relaxed);
    slot.gpu_bits.store(std::bit_cast<std::uint32_t>(gpu), std::memory_order_relaxed);
    slot.valid.store(true, std::memory_order_relaxed);
    slot.sequence.store(sequence + 2U, std::memory_order_release);  // even: complete
}

void PerfTrace::begin_frame() {
    render_churn::frame = {};
    render_sync::frame.clear();
    frame_entry_ = Clock::now();
    if (output_ && render_timing_ && !render_timing_sync_ && viewport_.is_valid()) {
        // One callback per frame on the render thread; it reads the render times there (no main/render sync).
        RenderingServer::get_singleton()->call_on_render_thread(callable_mp_static(&PerfTrace::render_thread_sample)
            .bind(static_cast<int64_t>(Engine::get_singleton()->get_frames_drawn()), viewport_));
    }
    const auto ms = [](const Clock::duration elapsed) { return std::chrono::duration<double, std::milli>(elapsed).count(); };
    wall_frame_ms_ = previous_entry_ ? ms(frame_entry_ - *previous_entry_) : 0.0;
    outside_viewer_ms_ = previous_report_end_ ? ms(frame_entry_ - *previous_report_end_) : 0.0;
    previous_entry_ = frame_entry_;
}

void PerfTrace::frame(const Frame& frame) {
    if (!output_) return;
    const double viewer_main_ms = std::chrono::duration<double, std::milli>(Clock::now() - frame_entry_).count();
    // Opt-in attribution of the reporting tail excluded from viewer_main_ms.
    // Non-query work includes CSV formatting/writes; the final timing fields
    // themselves are outside this interval. Frame/tick identify every sample.
    const auto report_began = fine_particle_timings_ ? Clock::now() : Clock::time_point{};
    double render_query_ms{}, performance_query_ms{}, setup_query_ms{}, display_query_ms{};
    const auto query = [&](double& elapsed, auto&& read) {
        if (!fine_particle_timings_) return read();
        const auto began = Clock::now();
        const auto value = read();
        elapsed += std::chrono::duration<double, std::milli>(Clock::now() - began).count();
        return value;
    };
    auto* server = RenderingServer::get_singleton();
    auto* performance = Performance::get_singleton();
    // Render times: by default the newest sample the render thread published (render_thread_sample), with its age in
    // frames; with --eawr-perf-render-timing-sync the main-thread getters, which make the Separate render thread
    // synchronize with the main thread on every frame (the engine warns). --eawr-perf-no-render-timing: empty columns.
    const bool timed = render_timing_ && viewport_.is_valid();
    double cpu{}, gpu{};
    std::optional<std::uint64_t> lag;
    if (timed && render_timing_sync_) {
        cpu = query(render_query_ms, [&] { return server->viewport_get_measured_render_time_cpu(viewport_); });
        gpu = query(render_query_ms, [&] { return server->viewport_get_measured_render_time_gpu(viewport_); });
        lag = 0;
    } else if (timed) {
        const RenderTimes& slot = render_times_;
        for (int attempt = 0; attempt < 4 && !lag; ++attempt) {
            const std::uint32_t before = slot.sequence.load(std::memory_order_acquire);
            if ((before & 1U) != 0U) continue;  // the render thread is writing
            const bool valid = slot.valid.load(std::memory_order_relaxed);
            const std::uint64_t sampled = slot.frame.load(std::memory_order_relaxed);
            const float read_cpu = std::bit_cast<float>(slot.cpu_bits.load(std::memory_order_relaxed));
            const float read_gpu = std::bit_cast<float>(slot.gpu_bits.load(std::memory_order_relaxed));
            std::atomic_thread_fence(std::memory_order_acquire);
            if (slot.sequence.load(std::memory_order_relaxed) != before || !valid) continue;
            const auto now = static_cast<std::uint64_t>(Engine::get_singleton()->get_frames_drawn());
            cpu = read_cpu;
            gpu = read_gpu;
            lag = now >= sampled ? now - sampled : 0U;
        }
    }
    const double process = query(performance_query_ms, [&] { return performance->get_monitor(Performance::TIME_PROCESS); }) * 1000.0;
    output_ << frames_++ << ',' << std::fixed << std::setprecision(3) << frame.frame_ms << ',' << process << ',';
    if (render_timing_ && lag) output_ << cpu << ',' << gpu;
    else output_ << ',';
    output_
            << ',' << static_cast<std::uint64_t>(query(performance_query_ms, [&] { return performance->get_monitor(Performance::RENDER_TOTAL_DRAW_CALLS_IN_FRAME); }))
            << ',' << static_cast<std::uint64_t>(query(performance_query_ms, [&] { return performance->get_monitor(Performance::RENDER_TOTAL_OBJECTS_IN_FRAME); }))
            << ',' << static_cast<std::uint64_t>(query(performance_query_ms, [&] { return performance->get_monitor(Performance::RENDER_TOTAL_PRIMITIVES_IN_FRAME); }))
            << ',' << frame.presented_tick << ',' << frame.units << ',' << frame.projectiles << ',' << frame.effects << ','
            << frame.effect_particles << ',' << frame.emitter_particles << ',' << frame.particle_ms << ',' << frame.ticks
            << ',' << frame.tick_ms << ',' << frame.submit_ms << ',' << frame.pieces << ',' << frame.sent
            << ',' << frame.bookkeeping_ms << ',' << frame.hud_ms << ',' << frame.audio_ms << ',' << frame.fog_ms << ',' << frame.pose_ms << ',' << frame.compose_ms
            << ',' << frame.refresh_ms << ',' << frame.opacity_ms
            << ',' << frame.ai_ms << ',' << frame.ai_worst_ms << ',' << frame.lua_ms << ',' << frame.lua_worst_ms
            << ',' << frame.particle_work.streams << ',' << frame.particle_work.uploads << ',' << frame.particle_work.replacements
            << ',' << frame.particle_work.conversion_ms << ',' << frame.particle_work.submission_ms
            << ',' << frame.emitter_prepare_ms << ',' << frame.projectile_prepare_ms << ',' << frame.clone_prepare_ms
            << ',' << wall_frame_ms_ << ',' << viewer_main_ms << ',' << outside_viewer_ms_
            << ',' << query(setup_query_ms, [&] { return server->get_frame_setup_time_cpu(); }) << ',' << frame.tick_wait_ms << ',' << frame.live_frame_ms
            << ',' << frame.session_tail_ms << ',' << frame.clip_pose_ms << ',' << frame.emitter_frame_ms
            << ',' << frame.effects_frame_ms << ',' << frame.debris_frame_ms
            << ',' << frame.idle_frame_ms << ',' << frame.idle_sample_ms << ',' << frame.idle_upload_ms
            << ',' << frame.particle_work.groups << ',' << frame.particle_work.visible_groups
            << ',' << frame.particle_work.prepared_groups << ',' << frame.particle_work.stepped_groups;
    for (const auto& timing : {frame.emitter_timing,frame.effects_timing,frame.debris_timing}) {
        output_ << ',' << timing.spawn_cpu_ms
            << ',' << timing.spawn_backend_ms
            << ',' << timing.scalar_step_ms
            << ',' << timing.scalar_build_ms
            << ',' << timing.batch_step_cpu_ms
            << ',' << timing.batch_build_cpu_ms
            << ',' << timing.executor_ms
            << ',' << timing.executor_wait_dispatch_ms
            << ',' << timing.commit_ms;
    }
    output_ << ',' << frame.world_ms << ',' << frame.worker_ms << ',' << frame.serial_ms << ',' << frame.sim_fog_ms
            << ",\"";
    for (const auto& [name, elapsed] : frame.worker_phases) output_ << name << '=' << elapsed << ';';
    output_ << "\"," << static_cast<int>(query(display_query_ms, [&] { return DisplayServer::get_singleton()->window_get_vsync_mode(); }))
            << ',' << query(display_query_ms, [&] { return Engine::get_singleton()->get_max_fps(); })
            << ',' << frame.sim_lock_ms << ',' << frame.sim_publish_ms;
    for (const bool caller : {true, false}) {
        std::array<double, 5> stages{};
        for (const auto& timing : {frame.emitter_timing, frame.effects_timing, frame.debris_timing}) {
            const auto& measured = caller ? timing.main_stages_ms : timing.worker_stages_ms;
            for (std::size_t phase = 0; phase < stages.size(); ++phase) stages[phase] += measured[phase];
        }
        for (const double elapsed : stages) output_ << ',' << elapsed;
    }
    const auto& skin = frame.idle_skin_work;
    output_ << ',' << frame.idle_placements << ',' << frame.idle_surfaces
            << ',' << skin.validations << ',' << skin.builds << ',' << skin.bindings
            << ',' << skin.palette_uploads << ',' << skin.billboard_uploads << ',' << skin.bone_uploads
            << ',' << skin.validation_ms << ',' << skin.build_ms << ',' << skin.upload_ms << ',' << skin.binding_ms;
    output_ << ",\"";
    for (const auto& [name, elapsed] : frame.serial_phases) output_ << name << '=' << elapsed << ';';
    output_ << '"';
    for (const double elapsed : frame.emitter_owner_ms) output_ << ',' << elapsed;
    for (const double elapsed : frame.effects_owner_ms) output_ << ',' << elapsed;
    for (const auto count : frame.effects_owner_counts) output_ << ',' << count;
    output_ << ',' << frame.particle_work.retirement_ms;
    output_ << ',' << frame.sim_completed_tick << ',' << frame.presentation_lag_ticks
            << ',' << frame.sim_pacing_lag_ms << ',' << frame.sim_discarded_wall_ms
            << ',' << frame.ui_accessor_lock_wait_ms << ",\"";
    for (const auto& [name, elapsed] : frame.ui_accessor_lock_phases) output_ << name << '=' << elapsed << ';';
    output_ << '"';
    output_ << ',' << (frame.clock_valid ? 1 : 0) << std::setprecision(17)
            << ',' << frame.clock_newest << ',' << frame.clock_before << ',' << frame.clock_after
            << ',' << frame.clock_advance << ',' << frame.clock_delta << ',' << frame.clock_rate
            << ',' << frame.clock_target_rate << ',' << (frame.clock_running ? 1 : 0)
            << ',' << frame.clock_frame_us << ',' << frame.clock_newest_published_us << std::setprecision(3);
    const auto& categories = render_categories::latest;
    output_ << ',' << (render_categories::enabled ? 1 : 0) << ',' << categories.frame << ',' << categories.sample_ms;
    for (const auto count : categories.viewport_draws) output_ << ',' << count;
    for (const auto& role : std::span{categories.roles}.first(static_cast<std::size_t>(render_categories::Role::debris)))
        output_ << ',' << role.submitted << ',' << role.retained << ',' << role.eligible_casters << ',' << role.retained_surfaces;
    for (const auto& calls : {frame.particle_work.bounds_calls, frame.particle_work.visibility_calls})
        output_ << ',' << calls.attempted << ',' << calls.sent << ',' << calls.skipped;
    for (const auto& role : std::span{categories.roles}.subspan(static_cast<std::size_t>(render_categories::Role::debris)))
        output_ << ',' << role.submitted << ',' << role.retained << ',' << role.eligible_casters << ',' << role.retained_surfaces;
    render_churn::write_csv_row(output_, render_churn::frame);
    output_ << ',' << frame.slots_grown << ',' << frame.slot_growth_ms
            << ',' << frame.launch_preload_fallbacks << ',' << frame.launch_read_bytes
            << ',' << frame.hangar_warm_ms << ',' << frame.hangar_warm_slots;
    if (fine_particle_timings_) {
        const double query_ms = render_query_ms + performance_query_ms + setup_query_ms + display_query_ms;
        const double report_ms = std::chrono::duration<double, std::milli>(Clock::now() - report_began).count();
        output_ << ',' << query_ms << ',' << report_ms - query_ms << ',' << render_query_ms
                << ',' << performance_query_ms << ',' << setup_query_ms << ',' << display_query_ms;
    } else output_ << ",,,,,,";
    output_ << ",\"";
    output_ << std::setprecision(6);
    for (const auto& [name, elapsed] : frame.sim_profile) output_ << name << '=' << elapsed << ';';
    output_ << '\"' << std::setprecision(3);
    output_ << ',' << frame.lane_wall_ms << ',' << frame.lane_start_delay_ms << ',' << frame.lane_join_wait_ms
            << ',' << frame.lane_violations;
    output_ << ',' << frame.lane_main_help_ms << ',' << frame.lane_main_help_tasks << ',' << frame.lane_retirement_ms
            << ',' << frame.particle_work.retire_destroys << ',' << frame.particle_work.retire_destroys_reused
            << ',' << frame.particle_work.retire_suspends << ',' << frame.particle_work.retire_suspends_terminal
            << ',' << frame.particle_work.draws_created << ',' << frame.particle_work.draws_filled
            << ',' << frame.particle_work.draws_reused << ',' << frame.particle_work.group_draws_created
            << ',' << frame.idle_uploaded << ',' << frame.idle_skipped << ',' << frame.idle_visited << ',' << frame.idle_disturbed;
    for (const auto cause : frame.idle_causes) output_ << ',' << cause;
    // The renderer already captured these values for this counter frame. Keep
    // every trace row so the JSON logging cadence cannot alias pose updates.
    if (render_categories::fighter_experiment()) {
        const auto& fighter = categories.fighter_pose;
        output_ << ',' << fighter.idle_samples << ',' << fighter.clip_samples
                << ',' << fighter.sample_cpu_ms << ',' << fighter.palette_cpu_ms
                << ',' << fighter.binding_cpu_ms << ',' << fighter.bindings << ',' << fighter.unit_emitters
                << ',' << categories.fighter_particle_emitters << ',' << categories.fighter_units
                << ',' << categories.fighter_hull_surfaces << ',' << categories.fighter_attachment_surfaces
                << ',' << categories.fighter_effect_surfaces << ',' << categories.fighter_requested_casters
                << ',' << categories.fighter_impostor_candidates << ',' << categories.fighter_impostor_quads;
    }
    if (particle_batch_census_) {
        const auto& census = frame.particle_work.census;
        output_ << ',' << census.streams << ',' << census.vertices << ',' << census.identical;
        for (const auto count : census.class_streams) output_ << ',' << count;
        for (const auto count : census.class_keys) output_ << ',' << count;
        output_ << ',' << frame.particle_work.merged_groups << ',' << frame.particle_work.merged_streams
                << ',' << frame.particle_work.merged_vertices << ',' << frame.particle_work.merged_replacements
                << ',' << frame.particle_work.merge_flush_ms;
        output_ << ',' << frame.particle_work.instanced_groups << ',' << frame.particle_work.instanced_emitters
                << ',' << frame.particle_work.instanced_rows << ',' << frame.particle_work.instanced_flush_ms
                << ',' << frame.particle_work.instanced_uploads << ',' << frame.particle_work.instanced_upload_rows;
    }
    for (const double value : frame.audio_laps) output_ << ',' << value;
    for (const std::uint64_t value : frame.audio_counts) output_ << ',' << value;
    output_ << ',' << frame.audio_play_ms;
    for (const std::uint64_t value : frame.audio_digests) output_ << ',' << value;
    output_ << ',' << frame.projectile_observe_ticks_ms << ',' << frame.projectile_observe_final_ms
            << ',' << frame.projectile_opacity_ms;
    render_sync::write_csv_row(output_, render_sync::frame);
    // Pipelines the engine compiled since the previous row, by cause (counters it answers without a render sync).
    constexpr Performance::Monitor pipeline_monitors[] = {
        Performance::PIPELINE_COMPILATIONS_CANVAS, Performance::PIPELINE_COMPILATIONS_MESH,
        Performance::PIPELINE_COMPILATIONS_SURFACE, Performance::PIPELINE_COMPILATIONS_DRAW,
        Performance::PIPELINE_COMPILATIONS_SPECIALIZATION};
    for (std::size_t index = 0; index < pipeline_compiles_.size(); ++index) {
        const double value = Performance::get_singleton()->get_monitor(pipeline_monitors[index]);
        output_ << ',' << static_cast<std::int64_t>(value - pipeline_compiles_[index]);
        pipeline_compiles_[index] = value;
    }
    output_ << ',' << frame.arrivals << ',' << frame.arrival_new_types << ",\"" << frame.arrival_types << '"';
    output_ << ',';
    if (lag) output_ << *lag;
    for (const double value : frame.bookkeeping_laps) output_ << ',' << value;
    for (std::size_t i = 0; i < 5; ++i) output_ << ',' << frame.submit_stages[i];
    for (const std::uint64_t value : frame.submit_counts) output_ << ',' << value;
    for (std::size_t i = 5; i < frame.submit_stages.size(); ++i) output_ << ',' << frame.submit_stages[i];
    output_ << ',' << frame.minimap_prepare_ms << ',' << frame.minimap_sync_ms;
    for (const double value : frame.hud_laps) output_ << ',' << value;
    output_ << ',' << frame.hud_hidden_panel_syncs;
    for (std::size_t i = 0U; i < frame.translation.size(); ++i) {
        const auto now = frame.translation[i], before = previous_translation_[i];
        output_ << ',' << (now >= before ? now - before : now);
    }
    previous_translation_ = frame.translation;
    output_ << '\n';
    previous_report_end_ = Clock::now();
}

std::pair<int, int> PerfTrace::viewport_size() {
    auto* tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
    if (tree == nullptr || tree->get_root() == nullptr) return {0, 0};
    const auto size = tree->get_root()->get_visible_rect().size;
    return {static_cast<int>(size.x), static_cast<int>(size.y)};
}

} // namespace eawr::presentation::godot_backend
