#pragma once

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ostream>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::gc_profile {

// Process-local diagnostics. Never saved, hashed, or used to make a decision.
// EAWR_GC_TICK_TRACE=<path> also turns the scopes on (see gc_tick_trace.hpp): a per-tick JSONL series for
// hitch hunting; the counters stay cumulative either way.
inline bool requested() {
#ifdef _MSC_VER
    char value[2]{};
    std::size_t length{};
    char path[2]{};
    std::size_t path_length{};
    const bool profile = getenv_s(&length, value, sizeof(value), "EAWR_PROFILE_GALACTIC_AI") == 0
        && std::string_view(value) == "1";
    (void)getenv_s(&path_length, path, sizeof(path), "EAWR_GC_TICK_TRACE"); // ERANGE sets the needed size; unset leaves 0
    return profile || path_length > 1;
#else
    const auto* value = std::getenv("EAWR_PROFILE_GALACTIC_AI");
    const auto* trace = std::getenv("EAWR_GC_TICK_TRACE");
    return (value && std::string_view(value) == "1") || (trace && *trace);
#endif
}
inline std::atomic<bool> enabled{requested()};
enum class Phase : std::size_t {
    ai_barrier_wall, scripted_hash_wall, frame_end_hash_wall, native_digest,
    lua_sync, make_snapshot, snapshot_ai, snapshot_other,
    runtime_prepare, world_bind,
    // S3a attribution scopes (serial, wall): nested under runtime_prepare / world_bind.
    prepare_freestore, prepare_reservations, prepare_connectivity, publish_routes, barrier_begin, path_table_prepass,
    world_compare, world_copy, world_catalog, world_producers, world_rows, forces, world_objects,
    world_visibility, world_economy, world_observed, world_input, world_view, world_release,
    compare_production, view_moved, freestore_publish, selection, goal_record_maintenance, usability_record_maintenance,
    barrier_commit, layer_replay, shadow_view, policy_snapshot,
    // prepare_connectivity attribution (serial, wall): the usability provider's publication, by step.
    conn_stealth, conn_rebind, conn_check, conn_par_setup, conn_par_knowledge, conn_par_access, conn_par_refresh,
    conn_par_sites, conn_par_players, conn_par_tail, conn_serial,
    // tick_income / snap_offers attribution (serial, wall).
    inc_gather, inc_phase, inc_commit,
    off_visible, off_fleets, off_reductions, off_menu, off_rest, off_compare, off_rebuild,
    // Tick-cost attribution scopes (serial, wall): the galactic session step and the script host around it.
    tick_galaxy_step, tick_commands, tick_discovery, tick_gather, tick_movement, tick_control, tick_income,
    tick_production, tick_conflict_tail, tick_fiscal, tick_victory, tick_population, tick_state_hash,
    tick_actor_delivery, tick_story_service, tick_game_step,
    // Hitch hunt (#6933): the live session's own steps around and inside GameSession::step (serial, wall).
    tick_submit_input, tick_autosave_request, tick_stage_battle, tick_process_commands, tick_step_world,
    tick_apply_returns, tick_finish_step, tick_publish,
    // Inside the scripted galactic step (serial, wall): the galactic object-script service and the admitted History turn.
    tick_object_scripts, tick_history,
    // Inside the object-script service (serial, wall): attachment reconcile, due-pump admission, the scheduler service.
    obj_reconcile, obj_admission, obj_service,
    // Inside a story service (serial, wall; the start step's hitch): the engine's preparation, the script run, the engine's
    // take, the global writes and the plot commit; a script's creation (its copy of the world, its probe) and the publication.
    story_prepare, story_run, story_take, story_globals, story_commit, spawn_create, spawn_probe, native_publish,
    // Battle hand-off on the sim thread (#9640; serial, wall): the entry service call and what it and stage_battle spend it on.
    be_entry_service, be_stage, be_stage_scripts, be_stage_create, be_stage_scripted, be_stage_hash, be_res_prep, be_res_reach_possible, be_res_prepare, be_res_reach_selected, be_res_build, be_res_rules, be_res_reach_exact, be_res_content, be_res_bind,
    pub_capture_saves, pub_save_sections, pub_views, pub_battle_frame, pub_preparation,
    bld_prefix, bld_upgrades, bld_main, bld_form, bld_content, bld_arrivals, bce_start, bce_content, cec_identity, cec_session, cec_rest, sc_sensors, sc_durability, sc_motion, sc_combat, sc_abilities, sc_drop,
    pres_content, pres_scene, pres_tables, pres_copy, id_encode, id_sha,
    snap_sorted, snap_observer, snap_menus, snap_economy_input, snap_forecast, snap_corruption, snap_offers, snap_construct,
    // The galactic AI manager's due services (serial, wall): which lifecycle service holds the barrier (#6933).
    svc_perception, svc_goals, svc_planning, svc_execution, svc_learning, svc_templates,
    // Inside the goal service and the selector inputs (serial, wall), for the outlier ticks of #7056.
    goal_propose, goal_allocate, goal_time, goal_fund, goal_maintain, goal_attach, selection_input, galactic_estimate,
    // The selector input by caller and by step (serial, wall), #7056.
    selection_input_goals, selection_input_exec, sel_world, sel_freestore, sel_contrast, sel_sites, sel_producers, sel_facts, sel_heroes,
    // Inside goal_allocate (serial, wall), #8542: the argument checks, the proposal-count copy, the alike-goal scan, the desire equation, the
    // candidate-plan loop, and the identity commit.
    goal_alloc_validate, goal_alloc_counts, goal_alloc_like, goal_alloc_equation, goal_alloc_plans, goal_alloc_commit,
    // The producer catalog refresh (serial, wall), #8542 step B: the whole refresh, and how many refreshes shared the previous job list (a count
    // only, recorded without time).
    prod_refresh, prod_shared,
    // Async AI window phases on the sim thread (serial, wall; step 5 numbers): the adoption of a finished window, the apply of due
    // slices, the window cut (publication, pre-cut, lane shell refresh, deliveries, inbox drain), the lane-shell refresh alone, and
    // the window body (attempts: services, commit, publication). The body runs inline today; a lane thread moves it off the sim thread.
    ai_adopt, ai_apply, ai_cut, ai_cut_lane_refresh, ai_window_body,
    // Async step 4 (sim thread, wall): the wait for the lane thread at the join (counted once per window that had to wait).
    ai_lane_wait,
    // From here on the phases are per-thread CPU sums (the tick trace's cpu_summed group starts at `perception`).
    perception, perception_record_maintenance, perception_lock_wait, economy_lock_wait, count
};
inline constexpr std::array<std::string_view, static_cast<std::size_t>(Phase::count)> names{
    "ai_barrier_wall", "scripted_hash_wall", "frame_end_hash_wall", "native_digest",
    "lua_sync", "make_snapshot", "snapshot_ai", "snapshot_other",
    "runtime_prepare", "world_bind",
    "prepare_freestore", "prepare_reservations", "prepare_connectivity", "publish_routes", "barrier_begin", "path_table_prepass",
    "world_compare", "world_copy", "world_catalog", "world_producers", "world_rows", "forces", "world_objects",
    "world_visibility", "world_economy", "world_observed", "world_input", "world_view", "world_release",
    "compare_production", "view_moved", "freestore_publish", "selection", "goal_record_maintenance", "usability_record_maintenance",
    "barrier_commit", "layer_replay", "shadow_view", "policy_snapshot",
    "conn_stealth", "conn_rebind", "conn_check", "conn_par_setup", "conn_par_knowledge", "conn_par_access", "conn_par_refresh",
    "conn_par_sites", "conn_par_players", "conn_par_tail", "conn_serial",
    "inc_gather", "inc_phase", "inc_commit",
    "off_visible", "off_fleets", "off_reductions", "off_menu", "off_rest", "off_compare", "off_rebuild",
    "tick_galaxy_step", "tick_commands", "tick_discovery", "tick_gather", "tick_movement", "tick_control", "tick_income",
    "tick_production", "tick_conflict_tail", "tick_fiscal", "tick_victory", "tick_population", "tick_state_hash",
    "tick_actor_delivery", "tick_story_service", "tick_game_step",
    "tick_submit_input", "tick_autosave_request", "tick_stage_battle", "tick_process_commands", "tick_step_world",
    "tick_apply_returns", "tick_finish_step", "tick_publish",
    "tick_object_scripts", "tick_history",
    "obj_reconcile", "obj_admission", "obj_service",
    "story_prepare", "story_run", "story_take", "story_globals", "story_commit", "spawn_create", "spawn_probe", "native_publish",
    "be_entry_service", "be_stage", "be_stage_scripts", "be_stage_create", "be_stage_scripted", "be_stage_hash", "be_res_prep", "be_res_reach_possible", "be_res_prepare", "be_res_reach_selected", "be_res_build", "be_res_rules", "be_res_reach_exact", "be_res_content", "be_res_bind",
    "pub_capture_saves", "pub_save_sections", "pub_views", "pub_battle_frame", "pub_preparation",
    "bld_prefix", "bld_upgrades", "bld_main", "bld_form", "bld_content", "bld_arrivals", "bce_start", "bce_content", "cec_identity", "cec_session", "cec_rest", "sc_sensors", "sc_durability", "sc_motion", "sc_combat", "sc_abilities", "sc_drop",
    "pres_content", "pres_scene", "pres_tables", "pres_copy", "id_encode", "id_sha",
    "snap_sorted", "snap_observer", "snap_menus", "snap_economy_input", "snap_forecast", "snap_corruption", "snap_offers", "snap_construct",
    "svc_perception", "svc_goals", "svc_planning", "svc_execution", "svc_learning", "svc_templates",
    "goal_propose", "goal_allocate", "goal_time", "goal_fund", "goal_maintain", "goal_attach", "selection_input", "galactic_estimate",
    "selection_input_goals", "selection_input_exec", "sel_world", "sel_freestore", "sel_contrast", "sel_sites", "sel_producers", "sel_facts", "sel_heroes",
    "goal_alloc_validate", "goal_alloc_counts", "goal_alloc_like", "goal_alloc_equation", "goal_alloc_plans", "goal_alloc_commit",
    "prod_refresh", "prod_shared",
    "ai_adopt", "ai_apply", "ai_cut", "ai_cut_lane_refresh", "ai_window_body", "ai_lane_wait",
    "perception", "perception_record_maintenance", "perception_lock_wait", "economy_lock_wait"};
struct Values { std::uint64_t calls{}, inclusive_ns{}, exclusive_ns{}; };
struct Counter { std::atomic<std::uint64_t> calls{}, inclusive_ns{}, exclusive_ns{}; };
inline std::array<Counter, names.size()> counters{};
using Snapshot = std::array<Values, names.size()>;
// The role of the thread a scope runs on (diagnostic labels, never read by a decision): the game (sim) thread, a worker of the game's
// pool, the AI lane thread, or a worker running a partition for the lane. `counters` above stay the sums over all roles.
enum class Role : std::size_t { game, game_pool, lane, lane_pool, count };
inline constexpr std::size_t role_count = static_cast<std::size_t>(Role::count);
inline constexpr std::array<std::string_view, role_count> role_names{"game", "game_pool", "lane", "lane_pool"};
// Set by the lane thread for its whole life and, for the duration of one partition, by the lane's executor on whichever thread runs it.
inline thread_local bool on_lane{};
// Set by a pool worker thread for its whole life (the sim's ThreadWorkerAdapter threads).
inline thread_local bool on_pool_worker{};
[[nodiscard]] inline Role current_role() noexcept {
    return static_cast<Role>((on_lane ? 2U : 0U) + (on_pool_worker ? 1U : 0U));
}
inline std::array<std::array<Counter, names.size()>, role_count> role_counters{};
using RoleSnapshot = std::array<Snapshot, role_count>;
inline thread_local bool in_ai{};
// Which service asks for the selector input (trace only, #7056): 1 goals, 2 execution, 0 other. Per thread.
inline thread_local unsigned selection_origin{};
class Scope;
inline thread_local Scope* current{};
// A count without time (one event of `phase`), recorded only while profiling is on. Diagnostic, never read by a decision.
inline void record(const Phase phase) noexcept {
    if (!enabled.load(std::memory_order_relaxed)) return;
    counters[static_cast<std::size_t>(phase)].calls.fetch_add(1, std::memory_order_relaxed);
}

class Scope final {
public:
    explicit Scope(Phase phase) noexcept : phase_(phase), active_(enabled.load(std::memory_order_relaxed)) {
        if (!active_) return;
        role_ = current_role();
        parent_ = current;
        current = this;
        start_ = std::chrono::steady_clock::now();
    }
    Scope(Phase fallback, Phase ai_context) noexcept : Scope(fallback) {
        if (active_ && in_ai) phase_ = ai_context;
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() {
        if (!active_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start_).count();
        const auto ns = elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0;
        current = parent_;
        if (parent_) parent_->children_ns_ += ns;
        auto& row = counters[static_cast<std::size_t>(phase_)];
        row.calls.fetch_add(1, std::memory_order_relaxed);
        row.inclusive_ns.fetch_add(ns, std::memory_order_relaxed);
        row.exclusive_ns.fetch_add(ns > children_ns_ ? ns - children_ns_ : 0, std::memory_order_relaxed);
        auto& by_role = role_counters[static_cast<std::size_t>(role_)][static_cast<std::size_t>(phase_)];
        by_role.calls.fetch_add(1, std::memory_order_relaxed);
        by_role.inclusive_ns.fetch_add(ns, std::memory_order_relaxed);
        by_role.exclusive_ns.fetch_add(ns > children_ns_ ? ns - children_ns_ : 0, std::memory_order_relaxed);
    }
private:
    Phase phase_;
    bool active_;
    Role role_{Role::game};
    Scope* parent_{};
    std::uint64_t children_ns_{};
    std::chrono::steady_clock::time_point start_{};
};

// Time inside the script engine on this thread (async AI T1): service_instance and create_instance wrap their whole body in a LuaScope, and
// the AI's FactionTimer reads the thread's running totals around each lifecycle service. Includes the native bindings a script calls, so
// it is an upper bound of the Lua VM's own time. Only the outermost scope on a thread counts. Observer data, off unless `enabled`.
// The totals are per thread and a timer reads them on the thread it was made on: while the factions' chains run on the lane thread that
// is right; once a chain runs on another thread (parallel factions) its FactionTimer and the window total must be summed per thread.
struct LuaTotals { std::uint64_t ns{}, calls{}; };
inline thread_local LuaTotals lua_totals{};
inline thread_local unsigned lua_depth{};
class LuaScope final {
public:
    LuaScope() noexcept : active_(enabled.load(std::memory_order_relaxed)) {
        if (!active_) return;
        outer_ = lua_depth++ == 0;
        if (outer_) start_ = std::chrono::steady_clock::now();
    }
    LuaScope(const LuaScope&) = delete;
    LuaScope& operator=(const LuaScope&) = delete;
    ~LuaScope() {
        if (!active_) return;
        --lua_depth;
        if (!outer_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
        lua_totals.ns += elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0;
        ++lua_totals.calls;
    }
private:
    bool active_, outer_{};
    std::chrono::steady_clock::time_point start_{};
};

template<class Function> auto timed(Phase phase, Function&& function) {
    Scope scope(phase);
    return std::forward<Function>(function)();
}
template<class Function> auto timed_ai(Function&& function) {
    if (!enabled.load(std::memory_order_relaxed)) return std::forward<Function>(function)();
    struct Context final {
        bool previous{in_ai};
        Context() { in_ai = true; }
        ~Context() { in_ai = previous; }
    } context;
    Scope scope(Phase::ai_barrier_wall);
    return std::forward<Function>(function)();
}
// Probe readers expose only diagnostic counters, never live game state. Keeping
// them beside the shared header scopes avoids a new engine-library dependency.
inline Snapshot snapshot() noexcept {
    Snapshot values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
        const auto& row = counters[i];
        values[i] = {row.calls.load(std::memory_order_relaxed), row.inclusive_ns.load(std::memory_order_relaxed),
            row.exclusive_ns.load(std::memory_order_relaxed)};
    }
    return values;
}
inline RoleSnapshot role_snapshot() noexcept {
    RoleSnapshot values{};
    for (std::size_t role = 0; role < role_count; ++role)
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto& row = role_counters[role][i];
            values[role][i] = {row.calls.load(std::memory_order_relaxed), row.inclusive_ns.load(std::memory_order_relaxed),
                row.exclusive_ns.load(std::memory_order_relaxed)};
        }
    return values;
}
// Read at a quiescent driven-frame boundary; no concurrent reset is supported.
inline Snapshot difference(const Snapshot& begin, const Snapshot& end) noexcept {
    Snapshot values{};
    for (std::size_t i = 0; i < values.size(); ++i)
        values[i] = {end[i].calls - begin[i].calls, end[i].inclusive_ns - begin[i].inclusive_ns,
            end[i].exclusive_ns - begin[i].exclusive_ns};
    return values;
}
inline double milliseconds(const Snapshot& frame, Phase phase) noexcept {
    return static_cast<double>(frame[static_cast<std::size_t>(phase)].inclusive_ns) / 1000000.0;
}
// Direct, nonoverlapping S0 subtotal; worker-summed phases are not budget inputs.
inline double compute_ms(const Snapshot& frame) noexcept {
    return milliseconds(frame, Phase::ai_barrier_wall) - milliseconds(frame, Phase::snapshot_ai)
        + milliseconds(frame, Phase::native_digest) + milliseconds(frame, Phase::lua_sync);
}
inline double hash_residual_ms(const Snapshot& frame) noexcept {
    return milliseconds(frame, Phase::scripted_hash_wall) + milliseconds(frame, Phase::frame_end_hash_wall)
        - milliseconds(frame, Phase::native_digest) - milliseconds(frame, Phase::lua_sync);
}
inline void write_frame(std::ostream& out, const Snapshot& frame, std::uint64_t tick) {
    out << "{\"tick\":" << tick << ",\"compute_subtotal_ms\":" << compute_ms(frame)
        << ",\"hash_wall_residual_ms\":" << hash_residual_ms(frame) << ",\"wall_phases\":{";
    constexpr auto cpu_begin = static_cast<std::size_t>(Phase::perception);
    for (std::size_t i = 0; i < frame.size(); ++i) {
        if (i == cpu_begin) out << "},\"worker_summed_cpu_phases\":{";
        out << (i && i != cpu_begin ? "," : "") << '"' << names[i] << "\":{\"calls\":" << frame[i].calls
            << ",\"inclusive_ns\":" << frame[i].inclusive_ns << ",\"exclusive_ns\":" << frame[i].exclusive_ns << '}';
    }
    out << "}}";
}
inline void write_budget(std::ostream& out, const std::vector<Snapshot>& frames) {
    out << "{\"estimator\":\"direct_scoped_subtotal\",\"target_p50_ms\":2,\"target_p95_ms\":8";
    if (frames.empty()) { out << ",\"samples\":0,\"p50_ms\":null,\"p95_ms\":null}"; return; }
    std::vector<double> compute;
    compute.reserve(frames.size());
    double residual{};
    for (const auto& frame : frames) { compute.push_back(compute_ms(frame)); residual += hash_residual_ms(frame); }
    std::sort(compute.begin(), compute.end());
    const auto p50 = compute[(compute.size() * 50 + 99) / 100 - 1];
    const auto p95 = compute[(compute.size() * 95 + 99) / 100 - 1];
    out << ",\"samples\":" << frames.size() << ",\"p50_ms\":" << p50 << ",\"p95_ms\":" << p95
        << ",\"within_subtotal_target\":" << (p50 <= 2.0 && p95 <= 8.0 ? "true" : "false")
        << ",\"hash_wall_residual_mean_ms\":" << residual / static_cast<double>(frames.size())
        << ",\"replay_compute_residual_ms\":null,\"caveat\":\"Scoped subtotal is not total AI compute: AI-context snapshots include temporary work; hash residual is not isolated AI work. Worker-summed CPU phases are separate. No paired replay; shared-host load and asynchronous hash waits affect wall times. Startup, save and restore are excluded.\"}";
}
} // namespace eawr::gc_profile
