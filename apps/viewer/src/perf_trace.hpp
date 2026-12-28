#pragma once

#include "bookkeeping_trace.hpp"
#include "hud_trace.hpp"

#include <cstdint>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include "battle_audio_trace.hpp"
#include "particle_adapter.hpp"
#include "eawr/presentation/godot/translation_trace.hpp"
#include "eawr/presentation/skin_pose_profile.hpp"

namespace eawr::presentation::godot_backend {

// --eawr-perf-trace <csv> (#601, docs/performance/battle-bench.md): one row per drawn frame of a live
// session with the frame's wall-clock time, the engine's process time (the viewer's own frame work,
// the live session's main-thread side included), the renderer's measured CPU and GPU time of the root
// viewport, its draw calls, objects and primitives, and what the frame showed: the presented tick,
// the units the local player sees, the projectiles in flight and the live battle-effect and unit
// emitter particles. A development measurement only: it reads timers and counters, never a command,
// a snapshot's state or a hash. The #558 performance overlay shows live values on screen; this
// writes the whole fight for the benchmark report.
class PerfTrace final {
public:
    struct Frame final {
        double frame_ms{};
        std::array<double, 9> submit_stages{};
        std::array<std::uint64_t, 3> submit_counts{};
        double clock_newest{}, clock_before{}, clock_after{}, clock_advance{}, clock_delta{}, clock_rate{}, clock_target_rate{};
        bool clock_valid{}, clock_running{};
        // steady_clock microseconds (since its epoch): the battle frame's start and the newest published tick's time.
        double clock_frame_us{}, clock_newest_published_us{};
        std::vector<std::pair<std::string, double>> sim_profile;
        std::uint64_t presented_tick{};
        std::uint64_t units{};
        std::uint64_t projectiles{};
        std::uint64_t effects{};
        std::uint64_t effect_particles{};
        std::uint64_t emitter_particles{};
        // #638: the main thread's wall-clock ms in the frame's unit emitters, battle effects and
        // breakoff props (stepping their particle systems, building and uploading the streams).
        double particle_ms{};
        double emitter_prepare_ms{};
        double projectile_prepare_ms{};
        double clone_prepare_ms{};
        double tick_wait_ms{};
        double live_frame_ms{};
        double session_tail_ms{};
        double clip_pose_ms{};
        double emitter_frame_ms{};
        std::array<double, 9> emitter_owner_ms{}, effects_owner_ms{};
        std::array<std::uint64_t, 3> effects_owner_counts{};
        double effects_frame_ms{};
        double debris_frame_ms{};
        double idle_frame_ms{};
        double idle_sample_ms{};
        double idle_upload_ms{};
        SkinPoseWork idle_skin_work{};
        std::size_t idle_placements{}, idle_surfaces{};
        // PF idle skin: placements whose palette upload ran / was skipped as unchanged this frame, the instances the
        // upload loops visited, and the placements the renderer reported disturbed (drained) before the upload.
        std::size_t idle_uploaded{}, idle_skipped{}, idle_visited{}, idle_disturbed{};
        std::array<std::uint64_t, 9> idle_causes{};
        GodotParticleBackend::FrameWork particle_work{};
        particles::RegistryTimings emitter_timing{}, effects_timing{}, debris_timing{};
        double bookkeeping_ms{};
        bookkeeping_trace::Laps bookkeeping_laps{};
        // L1.3 particle lane (0 with the lane off): the job's wall time on the lane thread, kick to the job's first
        // statement, the main thread blocked at the join, and guard hits in the window (counted, never aborting).
        double lane_wall_ms{}, lane_start_delay_ms{}, lane_join_wait_ms{};
        std::uint32_t lane_violations{};
        // PF lane-serial: main's time and tasks building lane batches inside the join wait (a); the lane thread's own
        // share of particle_retirement_ms (b step 1: the rest ran on main, e.g. retire_clones after the join).
        double lane_main_help_ms{}, lane_retirement_ms{};
        std::size_t lane_main_help_tasks{};
        std::size_t slots_grown{}; // This frame, not the session cumulative count.
        double slot_growth_ms{};
        std::size_t launch_preload_fallbacks{}; // Cumulative distinct fallback rosters.
        std::size_t arrivals{}, arrival_new_types{}; // Units that entered the battle since the previous row.
        std::string arrival_types;                   // "<type>[*]:<count>;", '*' = first of its type this battle.
        std::uint64_t launch_read_bytes{};
        double hangar_warm_ms{};            // #5097 PR 2: main-thread time of the hangar warm pass this frame
        std::size_t hangar_warm_slots{};    // slots (recipes and copies) that pass made this frame
        double hud_ms{};
        double minimap_prepare_ms{}, minimap_sync_ms{}; // HUD substeps before and after the particle join
        hud_trace::Laps hud_laps{};
        TranslationCounters translation{};
        std::size_t hud_hidden_panel_syncs{}; // hand-offs to panels of the command shell while the shell is hidden
        double audio_ms{};
        std::array<double, audio_trace::lap_count> audio_laps{};
        std::array<std::uint64_t, audio_trace::count_count> audio_counts{};
        double audio_play_ms{};
        double projectile_observe_ticks_ms{}, projectile_observe_final_ms{}, projectile_opacity_ms{};
        std::array<std::uint64_t, audio_trace::digest_count> audio_digests{};
        double fog_ms{};
        double pose_ms{};
        double compose_ms{};
        double refresh_ms{};
        double opacity_ms{};
        // #638: the simulation ticks completed since the previous row and their summed cost
        // (platform::LiveTickCost::total_ms), so a run shows whether the frame slowed the tick.
        std::uint64_t ticks{};
        double tick_ms{};
        // #957: of those ticks, the summed and the worst single tick's wall-clock ms in the AI's
        // barrier step and in the Lua service (the cost phases "ai" and "lua"), 0 without scripts.
        double ai_ms{};
        double ai_worst_ms{};
        double lua_ms{};
        double lua_worst_ms{};
        double world_ms{};
        double worker_ms{};
        double serial_ms{};
        double sim_fog_ms{};
        double sim_lock_ms{};
        double sim_publish_ms{};
        std::uint64_t sim_completed_tick{};
        double presentation_lag_ticks{};
        double sim_pacing_lag_ms{}, sim_discarded_wall_ms{};
        // Acquisition time for the wrapped LiveSession accessors, frame() and tick_costs_after() included;
        // excludes time spent holding a lock.
        double ui_accessor_lock_wait_ms{};
        std::vector<std::pair<std::string, double>> ui_accessor_lock_phases;
        std::vector<std::pair<std::string, double>> worker_phases;
        // Exclusive caller-thread costs already collected by the live session.
        std::vector<std::pair<std::string, double>> serial_phases;
        // #888: the main thread's wall-clock ms in the space view's snapshot build and renderer
        // submit, and the pieces that submit carried.
        double submit_ms{};
        std::uint64_t pieces{};
        std::uint64_t sent{}; // of those, the transforms sent to the engine
    };

    // The path of --eawr-perf-trace, nothing without it, or an error text.
    [[nodiscard]] static std::optional<std::string> parse(const godot::PackedStringArray& arguments, std::string& error);
    [[nodiscard]] static bool fine_particle_timings() noexcept { return fine_particle_timings_; }
    // --eawr-particle-batch-census appends the merged-draw sizing columns (counting only).
    [[nodiscard]] static bool particle_batch_census() noexcept { return particle_batch_census_; }
    // --eawr-sim-phase-profile adds typed jobs and callback timelines to the trace.
    [[nodiscard]] static bool detailed_sim_profile() noexcept { return detailed_sim_profile_; }
    [[nodiscard]] static bool sim_cadence_profile() noexcept { return sim_cadence_profile_; }
    // --eawr-perf-movers N (report path only, N clamped to 64): a second file <trace>.movers.csv with, per battle frame on which
    // the live step ran, one row per followed mover (drawn this frame and present in both snapshots): type id, owner, squadron-member
    // flag (refreshed on refills only; use type_id for the unit class), the presented position, the previous/latest per-tick simulation position, arrival frames, the local player's
    // visibility in both snapshots, the camera basis (camera_valid 0 = nan) and the frame's steady_clock time. Positions are
    // SOURCE (sim) coordinates; the camera is RENDER space (source (x, y) is render (x, -y)).
    [[nodiscard]] static std::size_t movers() noexcept { return movers_; }
    [[nodiscard]] std::ofstream& movers_output() noexcept { return movers_output_; }
    // --eawr-perf-screenshot-frames a,b,c (report path only, at most 16): the picture of the root viewport as drawn for each
    // named `frame` of the trace is written to <trace>.frame-<N>.png. The frame is requested while frame N is recorded and
    // read back at the start of frame N+1, when the viewport texture holds frame N. A bad list is refused whole with a message.
    [[nodiscard]] bool screenshot_wanted(std::uint64_t frame) const noexcept {
        return std::find(screenshot_frames_.begin(), screenshot_frames_.end(), frame) != screenshot_frames_.end();
    }
    [[nodiscard]] std::string screenshot_path(std::uint64_t frame) const { return path_ + ".frame-" + std::to_string(frame) + ".png"; }
    // --eawr-perf-screenshot-clips N (report path only, #9831, at most 32): the picture of the first frame of each camera shot on
    // which the near plane cuts a hull or the eye is inside one (movers.csv clip_* columns), written like the named frames.
    [[nodiscard]] static std::size_t clip_screenshots() noexcept { return clip_screenshots_; }
    [[nodiscard]] bool clip_screenshot_due(const std::uint64_t shot_id) noexcept {
        if (clip_taken_ >= clip_screenshots_ || (clip_taken_ > 0 && shot_id == clip_last_shot_)) return false;
        clip_last_shot_ = shot_id;
        ++clip_taken_;
        return true;
    }
    // The root viewport's size in pixels (the picture the screenshots and the camera columns refer to); 0x0 without a tree.
    [[nodiscard]] static std::pair<int, int> viewport_size();
    // False with --eawr-perf-no-render-timing: the render_cpu_ms and render_gpu_ms columns are left empty and the
    // root viewport's render-time measurement is never requested.
    // How the two columns are read: by default on the render thread (one call_on_render_thread callback queued per frame,
    // the newest finished sample written to the row, the frames since its read was queued in render_timing_lag_frames), so the trace never
    // makes the Separate render thread synchronize with the main thread. --eawr-perf-render-timing-sync restores the
    // main-thread getters, which DO synchronize every frame (lag 0; only for comparing with traces taken that way).
    [[nodiscard]] static bool render_timing() noexcept { return render_timing_; }
    [[nodiscard]] static bool render_timing_sync() noexcept { return render_timing_sync_; }

    [[nodiscard]] bool open(const std::string& path, std::string& error);
    // Monotonic entry-to-entry and extension/external intervals; engine delta and
    // the delayed Godot TIME_PROCESS maximum are separate observations.
    void begin_frame();
    // Appends the frame; the renderer's numbers are those of the frame drawn before this one.
    void frame(const Frame& frame);
    [[nodiscard]] std::uint64_t frames() const noexcept { return frames_; }

private:
    // The render thread's newest sample, behind a sequence lock: the render thread is its only writer, the main thread
    // its only reader (a read that overlaps a write retries). All fields are atomics, so neither side races.
    struct RenderTimes final {
        std::atomic<std::uint32_t> sequence{};
        std::atomic<std::uint64_t> frame{};      // the engine frame (frames drawn) the sample was queued in
        std::atomic<std::uint32_t> cpu_bits{}, gpu_bits{};
        std::atomic<bool> valid{};
    };
    static RenderTimes render_times_;
    // Runs on the render thread: reads the viewport's measured render times there, where the server answers directly.
    static void render_thread_sample(std::int64_t frame, godot::RID viewport);
    static bool fine_particle_timings_;
    static bool particle_batch_census_;
    static bool render_timing_;
    static bool render_timing_sync_;
    static bool detailed_sim_profile_;
    static bool sim_cadence_profile_;
    static std::size_t movers_;
    static std::vector<std::uint64_t> screenshot_frames_;
    static std::size_t clip_screenshots_;
    std::size_t clip_taken_{};
    std::uint64_t clip_last_shot_{};
    std::ofstream output_;
    std::ofstream movers_output_;
    std::string path_;
    godot::RID viewport_;
    TranslationCounters previous_translation_{};
    std::uint64_t frames_{};
    std::array<double, 5> pipeline_compiles_{}; // The engine's cumulative counters at the previous row.
    using Clock = std::chrono::steady_clock;
    std::optional<Clock::time_point> previous_entry_;
    std::optional<Clock::time_point> previous_report_end_;
    Clock::time_point frame_entry_{};
    double wall_frame_ms_{};
    double outside_viewer_ms_{};
};

} // namespace eawr::presentation::godot_backend
