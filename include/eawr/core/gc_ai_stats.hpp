#pragma once

// Diagnostics of the galactic AI window (async AI step 1): per-faction time inside a window, the window body, the sim thread's wait at
// the join, what the AI's world copies cost per table (rows, shallow bytes, ms) and the size of the AI script engine. T1 of the parallel
// factions work adds per-faction script-engine time, the window's phases (begin, serve, merge, commit), the join's lateness against the
// sim-thread wall time the lane had (also in game ticks), the largest faction's share of the window and the parallel gain bound for 4 and 8 threads. Process-local
// observer data in the style of gc_profile.hpp: never saved, hashed, or read by a decision. Everything is off unless gc_profile::enabled
// (EAWR_PROFILE_GALACTIC_AI=1 or a tick trace); a scope or call then costs one relaxed load.

#include "eawr/core/gc_profile.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include <map>
#include <mutex>

#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace eawr::gc_profile {

// ---- Per-table copy cost ---------------------------------------------------------------------------------------------------
// A section is one table the AI's world view copies: the rebuild of the AI's edited view (shadow_view), the start of an AI window's
// shell and the per-player shadow set-up. Rows are rows copied; bytes are shallow (rows * sizeof(row)): heap owned by a row is not counted.
enum class Copy : std::size_t {
    view_fleets, view_actors, view_detached, view_economy, view_control, view_production, view_observer, view_originals,
    view_blockers, view_victory, view_events, view_observations, view_income, view_assemble,
    // Inside view_income: the incremental basis projection, and the income order reconcile.
    view_income_basis, view_income_order,
    // A shadow purchase's private gather of the income sources (the copy of the income schema and the projection).
    shadow_purchase_income,
    lane_refresh_population, lane_refresh_invasions, lane_refresh_income_edges, lane_refresh_production_players, lane_refresh_base_credits,
    shadow_base_income, shadow_income_edges, shadow_graph,
    count
};
inline constexpr std::size_t copy_count = static_cast<std::size_t>(Copy::count);
inline constexpr std::array<std::string_view, copy_count> copy_names{
    "view_fleets", "view_actors", "view_detached", "view_economy", "view_control", "view_production", "view_observer", "view_originals",
    "view_blockers", "view_victory", "view_events", "view_observations", "view_income", "view_assemble",
    "view_income_basis", "view_income_order", "shadow_purchase_income",
    "lane_refresh_population", "lane_refresh_invasions", "lane_refresh_income_edges", "lane_refresh_production_players", "lane_refresh_base_credits",
    "shadow_base_income", "shadow_income_edges", "shadow_graph"};
struct CopyValues { std::uint64_t calls{}, rows{}, bytes{}, ns{}; };
struct CopyCounter { std::atomic<std::uint64_t> calls{}, rows{}, bytes{}, ns{}; };
inline std::array<std::array<CopyCounter, copy_count>, role_count> copy_counters{};
using CopySnapshot = std::array<std::array<CopyValues, copy_count>, role_count>;
inline CopySnapshot copy_snapshot() noexcept {
    CopySnapshot values{};
    for (std::size_t role = 0; role < role_count; ++role)
        for (std::size_t i = 0; i < copy_count; ++i) {
            const auto& row = copy_counters[role][i];
            values[role][i] = {row.calls.load(std::memory_order_relaxed), row.rows.load(std::memory_order_relaxed),
                row.bytes.load(std::memory_order_relaxed), row.ns.load(std::memory_order_relaxed)};
        }
    return values;
}
// Times one table copy: construct before the copy with the rows it will copy, destroy after it.
class CopyScope final {
public:
    CopyScope(Copy section, std::size_t rows, std::size_t row_bytes) noexcept
        : section_(section), rows_(rows), bytes_(rows * row_bytes), active_(enabled.load(std::memory_order_relaxed)) {
        if (!active_) return;
        role_ = current_role();
        start_ = std::chrono::steady_clock::now();
    }
    CopyScope(const CopyScope&) = delete;
    CopyScope& operator=(const CopyScope&) = delete;
    ~CopyScope() {
        if (!active_) return;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
        auto& row = copy_counters[static_cast<std::size_t>(role_)][static_cast<std::size_t>(section_)];
        row.calls.fetch_add(1, std::memory_order_relaxed);
        row.rows.fetch_add(rows_, std::memory_order_relaxed);
        row.bytes.fetch_add(bytes_, std::memory_order_relaxed);
        row.ns.fetch_add(elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0, std::memory_order_relaxed);
    }
private:
    Copy section_;
    std::uint64_t rows_, bytes_;
    bool active_;
    Role role_{Role::game};
    std::chrono::steady_clock::time_point start_{};
};

// ---- Window, faction, join and engine statistics -----------------------------------------------------------------------------
inline constexpr std::size_t ai_service_slots = 6; // perception, goals, planning, execution, learning, templates (GFS-A02 order)
inline constexpr std::array<std::string_view, ai_service_slots> ai_service_names{"perception", "goals", "planning", "execution", "learning", "templates"};

// Where a window body's time goes outside the faction chains: the attempt's begin, the serve loop (all virtual ticks), the ordered merge the
// serve loop ends each virtual tick with (inside serve), the script scheduler's tail chain (the unowned census, after the owner chains) and
// the commit and publication that follow the serve loop.
enum class WindowPhase : std::size_t { begin, serve, merge, tail, commit, count };
inline constexpr std::size_t window_phase_count = static_cast<std::size_t>(WindowPhase::count);
inline constexpr std::array<std::string_view, window_phase_count> window_phase_names{"begin", "serve", "merge", "tail", "commit"};

// A minimal text builder for the report lines (a header must not pull in <sstream>): doubles print with three decimals.
class TextLine final {
public:
    TextLine& operator<<(std::string_view text) { text_.append(text); return *this; }
    TextLine& operator<<(const char* text) { text_.append(text); return *this; }
    TextLine& operator<<(const std::string& text) { text_.append(text); return *this; }
    TextLine& operator<<(char c) { text_.push_back(c); return *this; }
    TextLine& operator<<(double value) {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "%.3f", value);
        text_.append(buffer);
        return *this;
    }
    template<class Integer, class = std::enable_if_t<std::is_integral_v<Integer> && !std::is_same_v<Integer, char> && !std::is_same_v<Integer, bool>>>
    TextLine& operator<<(Integer value) { text_.append(std::to_string(value)); return *this; }
    [[nodiscard]] std::string str() const { return text_; }
private:
    std::string text_;
};

class AiStats final {
public:
    static AiStats& instance() {
        static AiStats* const stats = new AiStats(); // never destroyed: no static-destruction order to get wrong
        return *stats;
    }
    // One window attempt starts: the per-faction sums of the open window restart.
    void window_begin() {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        open_.clear(); open_phase_ = {};
        open_steps_ = 0; open_step_makespan_ns_ = {};
        step_mark_ = std::chrono::steady_clock::now(); open_longest_step_ = {};
    }
    // One AI step (one virtual tick of the window: the services of every faction, the ordered merge and the tail) ended.
    // The factions' chain time since the previous step boundary is that step's per-faction time: the makespan of those chains on 4 and 8
    // threads and unlimited is what a design that forks and joins the factions at every step would pay (summed over the window's steps in
    // window_end), against the window-level fork's makespan of the per-faction window sums.
    void step_end() {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        std::vector<std::uint64_t> durations;
        StepSample step;
        for (auto& [player, window] : open_) {
            const auto now = window.total_ns + window.pump_ns;
            const auto took = now - window.step_base_ns;
            window.step_base_ns = now;
            if (took) durations.push_back(took);
            step.chains_ns += took;
            if (took > step.largest_ns) { step.largest_ns = took; step.largest_player = player; }
        }
        ++open_steps_;
        const auto mark = std::chrono::steady_clock::now();
        step.ns = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(mark - step_mark_).count());
        step.index = open_steps_;
        step_mark_ = mark;
        if (step.ns > open_longest_step_.ns) open_longest_step_ = step;
        if (!durations.empty())
            for (std::size_t k = 0; k < step_bound_threads.size(); ++k) open_step_makespan_ns_[k] += makespan(durations, step_bound_threads[k]);
    }
    // One faction's serve_player call (one virtual tick of the window) took total_ns, of which service_ns[i] ran service i.
    // lua_ns / lua_calls: the script-engine time and calls inside it (LuaScope), lua_service_ns[i] the same split by service.
    void faction(std::uint64_t player, const std::array<std::uint64_t, ai_service_slots>& service_ns, std::uint64_t total_ns,
        const std::array<std::uint64_t, ai_service_slots>& lua_service_ns, std::uint64_t lua_ns, std::uint64_t lua_calls) {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        auto& window = open_[player];
        window.total_ns += total_ns; window.lua_ns += lua_ns; window.lua_calls += lua_calls;
        for (std::size_t i = 0; i < ai_service_slots; ++i) { window.service_ns[i] += service_ns[i]; window.lua_service_ns[i] += lua_service_ns[i]; }
    }
    // One owner's script chain in the AI scheduler's service (a faction's plan and free-store scripts, run in ascending owner order after the
    // lifecycle services): ns wall including the capture before and the publication after it, lua_ns inside the script engine, instances
    // serviced. Owner 0 is the tail chain (no owner: the handle census); it is a window phase, not a faction.
    void chain(std::uint64_t owner, std::uint64_t ns, std::uint64_t lua_ns, std::uint64_t instances) {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        if (!owner) { open_phase_[static_cast<std::size_t>(WindowPhase::tail)] += ns; return; }
        auto& window = open_[owner];
        window.pump_ns += ns; window.lua_ns += lua_ns; window.pump_instances += instances;
    }
    // One phase of the open window attempt took ns (summed over the virtual ticks for the merge).
    void window_phase(WindowPhase phase, std::uint64_t ns) {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        open_phase_[static_cast<std::size_t>(phase)] += ns;
    }
    // The attempt's window body finished (attempt is 0 for the first try of a window, more for a retry).
    // window_lua_ns / window_lua_calls: everything the lane thread spent inside the script engine during the attempt, owners' chains or not.
    void window_end(std::uint64_t body_ns, std::size_t attempt, std::uint64_t window_lua_ns = 0, std::uint64_t window_lua_calls = 0) {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        // A retried attempt (attempt > 0) belongs to the window the first try started: only the first try counts a window (#8749 item 2).
        if (attempt == 0) ++windows_seen_;
        if (skip_windows_ && windows_seen_ <= skip_windows_) { // a warm-up window: not counted (EAWR_PROFILE_GALACTIC_AI_SKIP_WINDOWS)
            open_.clear(); open_phase_ = {};
            open_steps_ = 0; open_step_makespan_ns_ = {};
            return;
        }
        const auto role = current_role();
        ++windows_;
        if (role == Role::lane || role == Role::lane_pool) ++lane_windows_;
        if (attempt) ++retried_;
        keep(body_ns_, body_ns);
        keep(window_lua_, window_lua_ns); window_lua_total_ns_ += window_lua_ns; window_lua_calls_ += window_lua_calls;
        std::uint64_t sum{}, largest{}, lua_sum{};
        std::vector<std::uint64_t> durations;
        for (const auto& [player, window] : open_) {
            auto& faction = factions_[player];
            ++faction.windows;
            const auto chain_ns = window.total_ns + window.pump_ns;
            keep(faction.service_total_ns, window.total_ns);
            keep(faction.total_ns, chain_ns);
            keep(faction.pump_ns, window.pump_ns);
            keep(faction.lua_ns, window.lua_ns);
            faction.lua_calls += window.lua_calls; faction.pump_instances += window.pump_instances;
            for (std::size_t i = 0; i < ai_service_slots; ++i) { faction.service_ns[i] += window.service_ns[i]; faction.lua_service_ns[i] += window.lua_service_ns[i]; }
            sum += chain_ns; largest = std::max(largest, chain_ns); lua_sum += window.lua_ns;
            durations.push_back(chain_ns);
        }
        faction_sum_ns_ += sum; faction_largest_ns_ += largest; lua_sum_ns_ += lua_sum;
        if (body_ns > longest_window_.body_ns) longest_window_ = {body_ns, sum, open_steps_, windows_, open_longest_step_};
        if (sum) {
            keep(largest_share_, static_cast<double>(largest) / static_cast<double>(sum));
            keep(lua_share_, static_cast<double>(lua_sum) / static_cast<double>(sum));
            keep(largest_of_body_, body_ns ? static_cast<double>(largest) / static_cast<double>(body_ns) : 0.0);
            for (std::size_t k = 0; k < bound_threads.size(); ++k) bound_makespan_ns_[k] += makespan(durations, bound_threads[k]);
            bound_sum_ns_ += sum;
            // Busy factions, and the two forking designs' body time: the serial part (everything in the body that is not a faction's chain)
            // plus the factions' makespan, once per window or once per step.
            std::size_t active{}, busy{};
            for (const auto duration : durations) { if (duration) ++active; if (duration * 10 >= sum) ++busy; }
            keep(active_factions_, static_cast<double>(active)); keep(busy_factions_, static_cast<double>(busy));
            const std::uint64_t serial = body_ns > sum ? body_ns - sum : 0;
            keep(serial_share_, body_ns ? static_cast<double>(serial) / static_cast<double>(body_ns) : 0.0);
            keep(steps_, static_cast<double>(open_steps_));
            if (open_steps_ && body_ns) {
                for (std::size_t k = 0; k < step_bound_threads.size(); ++k) {
                    const auto window_body = serial + makespan(durations, step_bound_threads[k]);
                    const auto step_body = serial + open_step_makespan_ns_[k];
                    if (!window_body || !step_body) continue;
                    keep(window_gain_[k], static_cast<double>(body_ns) / static_cast<double>(window_body));
                    keep(step_gain_[k], static_cast<double>(body_ns) / static_cast<double>(step_body));
                    const double saved_window = body_ns > window_body ? static_cast<double>(body_ns - window_body) : 0.0;
                    const double saved_step = body_ns > step_body ? static_cast<double>(body_ns - step_body) : 0.0;
                    if (saved_window > 0.0) keep(step_kept_[k], saved_step / saved_window);
                    step_body_sum_ns_[k] += body_ns; window_fork_ns_[k] += window_body; step_fork_ns_[k] += step_body;
                }
            }
        }
        for (std::size_t i = 0; i < window_phase_count; ++i) keep(phase_ns_[i], open_phase_[i]);
        open_.clear(); open_phase_ = {};
        open_steps_ = 0; open_step_makespan_ns_ = {};
    }
    // The sim thread called join_lane: waited says the lane was still running, wait_ns how long the call blocked, available_ns the sim
    // thread's WALL time between the lane's start and this call (what the lane had before anything could wait for it; 0 = unknown, the
    // window started with the profile off), ticks the game ticks of that span (K - 1: the join is at the window's last tick).
    // A join with no start clock is left out whole (#8749 item 3): its wait would sit in the wait sum with nothing in the available
    // sum, and the wait share is wait / (available + wait) over one set of windows.
    void join(bool waited, std::uint64_t wait_ns, std::uint64_t available_ns, std::uint64_t ticks = 0) {
        if (!enabled.load(std::memory_order_relaxed) || !available_ns) return;
        const std::lock_guard lock(mutex_);
        if (skip_windows_ && windows_seen_ <= skip_windows_) return; // the join of a warm-up window (an inline window has none, so no separate count)
        ++joins_;
        window_ticks_ = std::max(window_ticks_, ticks);
        if (waited) { ++joins_waited_; wait_sum_ns_ += wait_ns; wait_max_ns_ = std::max(wait_max_ns_, wait_ns); keep(late_ns_, wait_ns); }
        keep(join_wait_ns_, waited ? wait_ns : 0);
        if (available_ns) { keep(available_ns_, available_ns); available_sum_ns_ += available_ns; available_ticks_ += ticks; }
    }
    // The AI script engine, as the lane saw it after a window: Lua states and their GC-counted bytes (a lower bound of the resident size),
    // the library modules loaded into it and their source bytes.
    void engine(std::uint64_t lua_states, std::uint64_t lua_bytes) {
        if (!enabled.load(std::memory_order_relaxed)) return;
        const std::lock_guard lock(mutex_);
        lua_states_ = lua_states; lua_bytes_ = lua_bytes; lua_bytes_peak_ = std::max(lua_bytes_peak_, lua_bytes);
    }
    // Set once when the engine is created (always measured, a few clock reads per session). resident_* are the process's working set and
    // private bytes across the engine's creation (0 when the platform gives none): the engine's own resident cost, allocator noise included.
    void engine_created(std::uint64_t scheduler_ns, std::uint64_t engine_ns, std::uint64_t modules, std::uint64_t module_bytes,
        std::uint64_t resident_delta = 0, std::uint64_t private_delta = 0) {
        const std::lock_guard lock(mutex_);
        scheduler_ns_ = scheduler_ns; engine_setup_ns_ = engine_ns; modules_ = modules; module_bytes_ = module_bytes;
        resident_delta_ = resident_delta; private_delta_ = private_delta;
    }
    // Plain text lines for the live goal output and the headless summary.
    [[nodiscard]] std::vector<std::string> describe() const {
        std::vector<std::string> lines;
        const std::lock_guard lock(mutex_);
        const auto ms = [](double ns) { return ns / 1.0e6; };
        const auto fixed = [](double value) { TextLine out; out << value; return out.str(); };
        {
            TextLine line;
            line << "ai-engine: scheduler create " << fixed(ms(static_cast<double>(scheduler_ns_))) << " ms, engine setup "
                 << fixed(ms(static_cast<double>(engine_setup_ns_))) << " ms (incl. scheduler), " << modules_ << " library modules "
                 << module_bytes_ << " source bytes; lua " << lua_states_ << " states, " << lua_bytes_ << " GC bytes (peak " << lua_bytes_peak_
                 << ", lower bound of resident size); engine creation grew the working set by " << resident_delta_ << " bytes, private bytes by "
                 << private_delta_;
            lines.push_back(line.str());
            // An engine per faction repeats the scheduler's copy of the module manifest, not the script instances (those exist per plan today).
            const auto engines = static_cast<std::uint64_t>(factions_.size());
            TextLine each;
            each << "ai-engine-per-faction: " << engines << " factions; one engine each repeats the module source copy (" << module_bytes_
                 << " bytes) " << (engines ? engines - 1 : 0) << " more times = " << (engines ? engines - 1 : 0) * module_bytes_
                 << " bytes lower bound; a Lua state belongs to one script instance (" << lua_states_ << " now, "
                 << (lua_states_ ? lua_bytes_ / lua_states_ : 0) << " GC bytes per state on average), not to the scheduler";
            lines.push_back(each.str());
        }
        if (!enabled.load(std::memory_order_relaxed) && windows_ == 0 && joins_ == 0) {
            lines.push_back("ai-window: counters off (set EAWR_PROFILE_GALACTIC_AI=1 or pass --gc-tick-trace)");
            return lines;
        }
        {
            TextLine line;
            line << "ai-window: " << windows_ << " windows (" << lane_windows_ << " on the lane, " << windows_ - lane_windows_ << " inline), "
                 << retried_ << " retried; body ms p50 " << fixed(percentile_ms(body_ns_, 0.5)) << " p99 " << fixed(percentile_ms(body_ns_, 0.99))
                 << " max " << fixed(percentile_ms(body_ns_, 1.0)) << "; factions sum/largest per window " << fixed(faction_largest_ns_
                    ? static_cast<double>(faction_sum_ns_) / static_cast<double>(faction_largest_ns_) : 0.0)
                 << " (the parallel gain bound); join: " << joins_ << " calls, " << joins_waited_ << " waited, wait ms sum "
                 << fixed(ms(static_cast<double>(wait_sum_ns_))) << " max " << fixed(ms(static_cast<double>(wait_max_ns_)));
            lines.push_back(line.str());
        }
        {
            TextLine line;
            line << "ai-largest: the biggest faction chain (services + script chain) is " << fixed(mean(largest_share_) * 100.0) << "% of the window's chain time on average (p50 "
                 << fixed(percentile(largest_share_, 0.5) * 100.0) << "% p99 " << fixed(percentile(largest_share_, 0.99) * 100.0) << "% max "
                 << fixed(percentile(largest_share_, 1.0) * 100.0) << "%), " << fixed(mean(largest_of_body_) * 100.0)
                 << "% of the window body; kill point if above 60%; script engine share of chain time "
                 << fixed(faction_sum_ns_ ? static_cast<double>(lua_sum_ns_) / static_cast<double>(faction_sum_ns_) * 100.0 : 0.0)
                 << "% (upper bound: includes the native bindings a script calls, p50 per window " << fixed(percentile(lua_share_, 0.5) * 100.0)
                 << "% p99 " << fixed(percentile(lua_share_, 0.99) * 100.0) << "%); all script engine time on the lane thread "
                 << fixed(ms(static_cast<double>(window_lua_total_ns_))) << " ms in " << window_lua_calls_ << " calls = "
                 << fixed(body_sum_ns() ? 100.0 * static_cast<double>(window_lua_total_ns_) / static_cast<double>(body_sum_ns()) : 0.0)
                 << "% of the window bodies (p50 per window " << fixed(percentile_ms(window_lua_, 0.5)) << " ms)";
            lines.push_back(line.str());
        }
        {
            TextLine line;
            line << "ai-parallel-bound: chain time sum / window makespan (list scheduling, longest first) with";
            for (std::size_t k = 0; k < bound_threads.size(); ++k)
                line << ' ' << bound_threads[k] << " threads " << fixed(bound_makespan_ns_[k] ? static_cast<double>(bound_sum_ns_) / static_cast<double>(bound_makespan_ns_[k]) : 0.0) << 'x';
            line << ", unlimited " << fixed(faction_largest_ns_ ? static_cast<double>(faction_sum_ns_) / static_cast<double>(faction_largest_ns_) : 0.0)
                 << "x (the window body's other time is not parallelised by these bounds)";
            lines.push_back(line.str());
        }
        {
            TextLine busy;
            busy << "ai-busy: factions with chain time per window p50 " << fixed(percentile(active_factions_, 0.5)) << " min " << fixed(percentile(active_factions_, 0.0))
                 << "; factions with at least 10% of the window's chain time p50 " << fixed(percentile(busy_factions_, 0.5)) << " min " << fixed(percentile(busy_factions_, 0.0))
                 << " max " << fixed(percentile(busy_factions_, 1.0));
            lines.push_back(busy.str());
            if (longest_window_.body_ns) {
                const auto ms = [](std::uint64_t ns) { return static_cast<double>(ns) / 1.0e6; };
                const auto& window = longest_window_;
                TextLine longest;
                longest << "ai-longest-window: window " << window.window << " body " << ms(window.body_ns) << " ms, " << window.steps
                        << " steps, faction chains " << ms(window.chains_ns) << " ms; its longest step " << window.step.index << ": "
                        << ms(window.step.ns) << " ms, chains " << ms(window.step.chains_ns) << " ms, largest faction "
                        << window.step.largest_player << " " << ms(window.step.largest_ns) << " ms";
                lines.push_back(longest.str());
            }
            TextLine line;
            line << "ai-step-bound: forking the factions at every AI step (" << fixed(percentile(steps_, 0.5)) << " steps per window p50) vs once per window; serial share of the body"
                 << " (body minus all chain time) p50 " << fixed(percentile(serial_share_, 0.5) * 100.0) << "% p99 " << fixed(percentile(serial_share_, 0.99) * 100.0) << "%;";
            static constexpr std::array<std::string_view, 3> labels{"4 threads", "8 threads", "unlimited"};
            for (std::size_t k = 0; k < step_bound_threads.size(); ++k) {
                const double all_kept = step_body_sum_ns_[k] > window_fork_ns_[k]
                    ? 100.0 * static_cast<double>(step_body_sum_ns_[k] > step_fork_ns_[k] ? step_body_sum_ns_[k] - step_fork_ns_[k] : 0)
                        / static_cast<double>(step_body_sum_ns_[k] - window_fork_ns_[k])
                    : 0.0;
                line << ' ' << labels[k] << ": body gain per window fork p50 " << fixed(percentile(window_gain_[k], 0.5)) << "x (all windows "
                     << fixed(window_fork_ns_[k] ? static_cast<double>(step_body_sum_ns_[k]) / static_cast<double>(window_fork_ns_[k]) : 0.0) << "x) vs per step fork p50 "
                     << fixed(percentile(step_gain_[k], 0.5)) << "x (all " << fixed(step_fork_ns_[k] ? static_cast<double>(step_body_sum_ns_[k]) / static_cast<double>(step_fork_ns_[k]) : 0.0)
                     << "x), per step keeps p50 " << fixed(percentile(step_kept_[k], 0.5) * 100.0) << "% p10 " << fixed(percentile(step_kept_[k], 0.1) * 100.0)
                     << "% of the window fork's saved time (all windows " << fixed(all_kept) << "%);";
            }
            lines.push_back(line.str());
        }
        {
            TextLine line;
            line << "ai-window-phases: ms per window, p50/p99 (sum over the window's virtual ticks; the chains are inside serve):";
            for (std::size_t i = 0; i < window_phase_count; ++i)
                line << ' ' << window_phase_names[i] << ' ' << fixed(percentile_ms(phase_ns_[i], 0.5)) << '/' << fixed(percentile_ms(phase_ns_[i], 0.99));
            line << " (merge is inside serve)";
            lines.push_back(line.str());
        }
        {
            TextLine line;
            line << "ai-lateness: " << joins_ << " joins, " << joins_waited_ << " late (" << fixed(joins_ ? 100.0 * static_cast<double>(joins_waited_) / static_cast<double>(joins_) : 0.0)
                 << "%); wait ms over all windows p50 " << fixed(percentile_ms(join_wait_ns_, 0.5)) << " p99 " << fixed(percentile_ms(join_wait_ns_, 0.99))
                 << "; over the late ones p50 " << fixed(percentile_ms(late_ns_, 0.5)) << " p99 " << fixed(percentile_ms(late_ns_, 0.99)) << " max "
                 << fixed(percentile_ms(late_ns_, 1.0)) << "; sim-thread wall time the lane had before the join p50 " << fixed(percentile_ms(available_ns_, 0.5))
                 << " p99 " << fixed(percentile_ms(available_ns_, 0.99)) << " vs lane body p50 " << fixed(percentile_ms(body_ns_, 0.5))
                 << "; join wait share of the windows' wall time (wait / (sim-thread time the lane had + wait)) "
                 << fixed(available_sum_ns_ + wait_sum_ns_ ? 100.0 * static_cast<double>(wait_sum_ns_) / static_cast<double>(available_sum_ns_ + wait_sum_ns_) : 0.0) << "%";
            if (window_ticks_ && available_ticks_) {
                // Wall time in game ticks: the mean sim-thread time per game tick over the windows that had a start clock.
                const double tick_ms = ms(static_cast<double>(available_sum_ns_)) / static_cast<double>(available_ticks_);
                line << "; K=" << window_ticks_ + 1 << " (the lane has " << window_ticks_ << " game ticks of " << fixed(tick_ms) << " ms each); late waits in game ticks p50 "
                     << fixed(percentile_ms(late_ns_, 0.5) / tick_ms) << " p99 " << fixed(percentile_ms(late_ns_, 0.99) / tick_ms) << " max "
                     << fixed(percentile_ms(late_ns_, 1.0) / tick_ms);
            }
            lines.push_back(line.str());
        }
        std::uint64_t all_total_ns{};
        for (const auto& [player, faction] : factions_)
            for (const auto ns : faction.total_ns) all_total_ns += ns;
        for (const auto& [player, faction] : factions_) {
            std::uint64_t total{}, lua{};
            for (const auto ns : faction.total_ns) total += ns;
            for (const auto ns : faction.lua_ns) lua += ns;
            TextLine line;
            line << "ai-faction " << player << ": " << faction.windows << " windows; chain ms/window p50 " << fixed(percentile_ms(faction.total_ns, 0.5))
                 << " p99 " << fixed(percentile_ms(faction.total_ns, 0.99)) << " max " << fixed(percentile_ms(faction.total_ns, 1.0))
                 << " (services p50 " << fixed(percentile_ms(faction.service_total_ns, 0.5)) << ", script chain p50 " << fixed(percentile_ms(faction.pump_ns, 0.5))
                 << " over " << (faction.windows ? faction.pump_instances / faction.windows : 0) << " instance services/window); share of all factions " << fixed(all_total_ns ? 100.0 * static_cast<double>(total) / static_cast<double>(all_total_ns) : 0.0)
                 << "%; script engine ms/window p50 " << fixed(percentile_ms(faction.lua_ns, 0.5)) << " p99 " << fixed(percentile_ms(faction.lua_ns, 0.99))
                 << " (" << fixed(total ? 100.0 * static_cast<double>(lua) / static_cast<double>(total) : 0.0) << "% of its time, "
                 << (faction.windows ? faction.lua_calls / faction.windows : 0) << " lifecycle script calls/window); mean ms by lifecycle service (script engine):";
            for (std::size_t i = 0; i < ai_service_slots; ++i)
                line << ' ' << ai_service_names[i] << ' ' << fixed(faction.windows ? ms(static_cast<double>(faction.service_ns[i])) / static_cast<double>(faction.windows) : 0.0)
                     << '(' << fixed(faction.windows ? ms(static_cast<double>(faction.lua_service_ns[i])) / static_cast<double>(faction.windows) : 0.0) << ')';
            lines.push_back(line.str());
        }
        return lines;
    }
    // For tests: leave out the first n windows and joins (see the constructor).
    void set_skip_windows(std::uint64_t n) {
        const std::lock_guard lock(mutex_);
        skip_windows_ = n;
    }
    // For tests: forget everything.
    void reset() {
        const std::lock_guard lock(mutex_);
        skip_windows_ = windows_seen_ = 0;
        open_.clear(); factions_.clear(); body_ns_.clear(); window_lua_.clear(); open_phase_ = {};
        window_lua_total_ns_ = window_lua_calls_ = 0;
        for (auto& samples : phase_ns_) samples.clear();
        largest_share_.clear(); lua_share_.clear(); largest_of_body_.clear(); join_wait_ns_.clear(); late_ns_.clear(); available_ns_.clear();
        active_factions_.clear(); busy_factions_.clear(); serial_share_.clear(); steps_.clear();
        for (std::size_t k = 0; k < step_bound_threads.size(); ++k) { window_gain_[k].clear(); step_gain_[k].clear(); step_kept_[k].clear(); }
        step_body_sum_ns_ = window_fork_ns_ = step_fork_ns_ = {};
        open_steps_ = 0; open_step_makespan_ns_ = {};
        open_longest_step_ = {}; longest_window_ = {};
        lua_sum_ns_ = bound_sum_ns_ = 0; bound_makespan_ns_ = {}; resident_delta_ = private_delta_ = 0;
        available_sum_ns_ = available_ticks_ = window_ticks_ = 0;
        windows_ = lane_windows_ = retried_ = joins_ = joins_waited_ = wait_sum_ns_ = wait_max_ns_ = 0;
        faction_sum_ns_ = faction_largest_ns_ = 0; lua_states_ = lua_bytes_ = lua_bytes_peak_ = 0;
        scheduler_ns_ = engine_setup_ns_ = modules_ = module_bytes_ = 0;
    }

private:
    // EAWR_PROFILE_GALACTIC_AI_SKIP_WINDOWS=<n>: the first n windows and their joins are left out of every statistic, so a run
    // from a fresh campaign can report its late game (a window is K game ticks) without the early months in the percentiles.
    AiStats() {
        std::string text;
#ifdef _MSC_VER
        char* raw{};
        std::size_t length{};
        if (_dupenv_s(&raw, &length, "EAWR_PROFILE_GALACTIC_AI_SKIP_WINDOWS") == 0 && raw) { text = raw; std::free(raw); }
#else
        if (const auto* raw = std::getenv("EAWR_PROFILE_GALACTIC_AI_SKIP_WINDOWS")) text = raw;
#endif
        skip_windows_ = text.empty() ? 0 : std::strtoull(text.c_str(), nullptr, 10);
    }
    struct OpenWindow {
        std::uint64_t total_ns{}, lua_ns{}, lua_calls{}, pump_ns{}, pump_instances{};
        std::uint64_t step_base_ns{}; // the chain time (services + script chain) at the last step boundary
        std::array<std::uint64_t, ai_service_slots> service_ns{}, lua_service_ns{};
    };
    struct Faction {
        std::uint64_t windows{}, lua_calls{}, pump_instances{};
        std::vector<std::uint64_t> total_ns, service_total_ns, pump_ns, lua_ns; // total_ns = services + the script chain
        std::array<std::uint64_t, ai_service_slots> service_ns{}, lua_service_ns{};
    };
    static constexpr std::array<std::size_t, 2> bound_threads{4, 8};
    // The per-window sample vectors stop growing after this many windows (about nine hours of game time at 15 ticks per window and 30 ticks a
    // second): a long profiled session keeps its first 65,536 windows in the percentiles, the sums and counters go on.
    static constexpr std::size_t max_samples = std::size_t{1} << 16;
    template<class T, class V> static void keep(std::vector<T>& samples, V value) {
        if (samples.size() < max_samples) samples.push_back(static_cast<T>(value));
    }
    // The step-bound columns: 4 and 8 threads and unlimited (as many as there are chains).
    static constexpr std::array<std::size_t, 3> step_bound_threads{4, 8, std::numeric_limits<std::size_t>::max()};
    // The makespan of the durations on `threads` equal workers, longest first onto the least loaded (the parallel gain bound's denominator).
    static std::uint64_t makespan(std::vector<std::uint64_t> durations, std::size_t threads) {
        std::sort(durations.begin(), durations.end(), [](std::uint64_t a, std::uint64_t b) { return a > b; });
        std::vector<std::uint64_t> load(std::max<std::size_t>(1, std::min(threads, std::max<std::size_t>(1, durations.size()))), 0);
        for (const auto duration : durations) *std::min_element(load.begin(), load.end()) += duration;
        return *std::max_element(load.begin(), load.end());
    }
    static double mean(const std::vector<double>& samples) {
        if (samples.empty()) return 0.0;
        double sum{};
        for (const auto value : samples) sum += value;
        return sum / static_cast<double>(samples.size());
    }
    // The value at fraction p of the sorted samples (nearest rank).
    static double percentile(std::vector<double> samples, double p) {
        if (samples.empty()) return 0.0;
        std::sort(samples.begin(), samples.end());
        const auto rank = static_cast<std::size_t>(std::max(1.0, std::ceil(p * static_cast<double>(samples.size()))));
        return samples[std::min(rank, samples.size()) - 1];
    }
    // The value at fraction p of the sorted samples (nearest rank), in milliseconds.
    static double percentile_ms(std::vector<std::uint64_t> samples, double p) {
        if (samples.empty()) return 0.0;
        std::sort(samples.begin(), samples.end());
        const auto rank = static_cast<std::size_t>(std::max(1.0, std::ceil(p * static_cast<double>(samples.size()))));
        return static_cast<double>(samples[std::min(rank, samples.size()) - 1]) / 1.0e6;
    }
    mutable std::mutex mutex_;
    std::map<std::uint64_t, OpenWindow> open_;
    std::map<std::uint64_t, Faction> factions_;
    std::vector<std::uint64_t> body_ns_, window_lua_;
    std::uint64_t window_lua_total_ns_{}, window_lua_calls_{};
    [[nodiscard]] std::uint64_t body_sum_ns() const noexcept {
        std::uint64_t sum{};
        for (const auto ns : body_ns_) sum += ns;
        return sum;
    }
    std::array<std::uint64_t, window_phase_count> open_phase_{};
    std::array<std::vector<std::uint64_t>, window_phase_count> phase_ns_{};
    std::vector<double> largest_share_, lua_share_, largest_of_body_;
    std::vector<std::uint64_t> join_wait_ns_, late_ns_, available_ns_;
    std::uint64_t lua_sum_ns_{}, bound_sum_ns_{}, resident_delta_{}, private_delta_{};
    std::uint64_t available_sum_ns_{}, available_ticks_{}, window_ticks_{};
    std::array<std::uint64_t, 2> bound_makespan_ns_{};
    // The open window's steps (virtual ticks closed by step_end) and the sum over the steps of each step's makespan (per column of step_bound_threads).
    std::uint64_t open_steps_{};
    std::array<std::uint64_t, 3> open_step_makespan_ns_{};
    // The longest step of the open window, and the longest window seen with its longest step (wall time, chain time).
    struct StepSample { std::uint64_t ns{}, chains_ns{}, largest_ns{}, largest_player{}, index{}; };
    struct WindowSample { std::uint64_t body_ns{}, chains_ns{}, steps{}, window{}; StepSample step; };
    std::chrono::steady_clock::time_point step_mark_{};
    StepSample open_longest_step_;
    WindowSample longest_window_;
    // Per finished window: factions with chain time, factions with at least a tenth of the window's chain time, the serial share of the
    // body, the steps; and per column the body gain with one fork per window and with one per step, and what the per-step fork keeps of
    // the per-window fork's saved time. The *_ns_ sums are over the windows that had steps.
    std::vector<double> active_factions_, busy_factions_, serial_share_, steps_;
    std::array<std::vector<double>, 3> window_gain_, step_gain_, step_kept_;
    std::array<std::uint64_t, 3> step_body_sum_ns_{}, window_fork_ns_{}, step_fork_ns_{};
    std::uint64_t skip_windows_{}, windows_seen_{};
    std::uint64_t windows_{}, lane_windows_{}, retried_{}, joins_{}, joins_waited_{}, wait_sum_ns_{}, wait_max_ns_{};
    std::uint64_t faction_sum_ns_{}, faction_largest_ns_{};
    std::uint64_t lua_states_{}, lua_bytes_{}, lua_bytes_peak_{};
    std::uint64_t scheduler_ns_{}, engine_setup_ns_{}, modules_{}, module_bytes_{};
};

// Times one faction's serve_player call and its services (the clock reads live here, so the simulation sources hold none: the boundary
// guard forbids a decision clock there). Records into AiStats when the profile is on; otherwise every call is a test of one flag.
class FactionTimer final {
public:
    explicit FactionTimer(std::uint64_t faction) noexcept : on_(enabled.load(std::memory_order_relaxed)), faction_(faction) {
        if (on_) { start_ = std::chrono::steady_clock::now(); lua_start_ = lua_totals; }
    }
    FactionTimer(const FactionTimer&) = delete;
    FactionTimer& operator=(const FactionTimer&) = delete;
    ~FactionTimer() {
        if (!on_) return;
        try {
            AiStats::instance().faction(faction_, service_ns_, since(start_), lua_service_ns_, lua_totals.ns - lua_start_.ns, lua_totals.calls - lua_start_.calls);
        } catch (...) {} // diagnostics never throw out
    }
    void service_begin() noexcept { if (on_) { service_start_ = std::chrono::steady_clock::now(); service_lua_start_ = lua_totals.ns; } }
    void service_end(std::size_t service) noexcept {
        if (!on_ || service >= ai_service_slots) return;
        service_ns_[service] += since(service_start_);
        lua_service_ns_[service] += lua_totals.ns - service_lua_start_;
    }
private:
    static std::uint64_t since(std::chrono::steady_clock::time_point from) noexcept {
        const auto took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count();
        return took > 0 ? static_cast<std::uint64_t>(took) : 0;
    }
    bool on_;
    std::uint64_t faction_;
    std::array<std::uint64_t, ai_service_slots> service_ns_{}, lua_service_ns_{};
    std::chrono::steady_clock::time_point start_{}, service_start_{};
    LuaTotals lua_start_{};
    std::uint64_t service_lua_start_{};
};

// Times one window phase and records it into AiStats (the window's begin, serve loop, ordered merge, commit). A test of one flag when off.
class WindowPhaseTimer final {
public:
    explicit WindowPhaseTimer(WindowPhase phase) noexcept : on_(enabled.load(std::memory_order_relaxed)), phase_(phase) {
        if (on_) start_ = std::chrono::steady_clock::now();
    }
    WindowPhaseTimer(const WindowPhaseTimer&) = delete;
    WindowPhaseTimer& operator=(const WindowPhaseTimer&) = delete;
    ~WindowPhaseTimer() {
        if (!on_) return;
        const auto took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
        try { AiStats::instance().window_phase(phase_, took > 0 ? static_cast<std::uint64_t>(took) : 0); } catch (...) {}
    }
private:
    bool on_;
    WindowPhase phase_;
    std::chrono::steady_clock::time_point start_{};
};

// Closes one AI step (one virtual tick of a window body: the factions' services, the ordered merge, the tail) in AiStats when it goes out of
// scope, also on a failure (the window attempt that follows starts its steps again). A test of one flag when off.
class StepScope final {
public:
    StepScope() noexcept : on_(enabled.load(std::memory_order_relaxed)) {}
    StepScope(const StepScope&) = delete;
    StepScope& operator=(const StepScope&) = delete;
    ~StepScope() {
        if (!on_) return;
        try { AiStats::instance().step_end(); } catch (...) {}
    }
private:
    bool on_;
};

// Times one owner's script chain inside the AI scheduler's service (scheduler.cpp: the chain loop): from its selection to its publication
// (the last chain's publication follows the loop, so its timer is held until then). Only when the service is the AI's (chain_of set); an
// owner's empty chain records nothing, but the tail (owner 0) is timed with no instance too: its census and final publication run for the
// managed handles, not for instances.
class ChainTimer final {
public:
    ChainTimer(std::uint64_t owner, bool ai_service, std::size_t instances) noexcept
        : on_(ai_service && (owner == 0 || instances != 0) && enabled.load(std::memory_order_relaxed)), owner_(owner), instances_(instances) {
        if (on_) { start_ = std::chrono::steady_clock::now(); lua_start_ = lua_totals.ns; }
    }
    ChainTimer(const ChainTimer&) = delete;
    ChainTimer& operator=(const ChainTimer&) = delete;
    ~ChainTimer() {
        if (!on_) return;
        const auto took = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start_).count();
        try { AiStats::instance().chain(owner_, took > 0 ? static_cast<std::uint64_t>(took) : 0, lua_totals.ns - lua_start_, instances_); } catch (...) {}
    }
private:
    bool on_;
    std::uint64_t owner_;
    std::size_t instances_;
    std::chrono::steady_clock::time_point start_{};
    std::uint64_t lua_start_{};
};

// One line per copy section that ran: calls, rows, shallow MiB and ms per role.
inline std::vector<std::string> describe_copies() {
    std::vector<std::string> lines;
    const auto snapshot = copy_snapshot();
    for (std::size_t i = 0; i < copy_count; ++i) {
        TextLine line;
        bool any = false;
        for (std::size_t role = 0; role < role_count; ++role) {
            const auto& v = snapshot[role][i];
            if (!v.calls) continue;
            if (!any) line << "ai-copy " << copy_names[i] << ':';
            any = true;
            line << ' ' << role_names[role] << " calls " << v.calls << " rows/call " << v.rows / v.calls << " KiB/call " << v.bytes / v.calls / 1024
                 << " ms/call " << static_cast<double>(v.ns) / 1.0e6 / static_cast<double>(v.calls)
                 << " ms total " << static_cast<double>(v.ns) / 1.0e6 << ';';
        }
        if (any) lines.push_back(line.str());
    }
    return lines;
}

// A live session (the viewer) has no summary of its own: writes this process's AI counter lines (describe, then the copy tables) to path,
// replacing the file. Returns false when the file cannot be written. Diagnostics only.
inline bool write_ai_stats_report(const std::string& path) noexcept {
    try {
        if (path.empty()) return false;
        std::FILE* file{};
#ifdef _MSC_VER
        if (fopen_s(&file, path.c_str(), "wb") != 0) file = nullptr;
#else
        file = std::fopen(path.c_str(), "wb");
#endif
        if (!file) return false;
        std::string text;
        for (const auto& line : AiStats::instance().describe()) { text += line; text.push_back('\n'); }
        for (const auto& line : describe_copies()) { text += line; text.push_back('\n'); }
        const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
        return std::fclose(file) == 0 && written;
    } catch (...) { return false; }
}
// At a session end: with the profile on and EAWR_PROFILE_GALACTIC_AI_REPORT=<path>, writes the report there (the later session of a
// process rewrites it with the counters so far).
inline void write_ai_stats_report_from_environment() noexcept {
    if (!enabled.load(std::memory_order_relaxed)) return;
    try {
        std::string path;
#ifdef _MSC_VER
        char* raw{};
        std::size_t length{};
        if (_dupenv_s(&raw, &length, "EAWR_PROFILE_GALACTIC_AI_REPORT") == 0 && raw) { path = raw; std::free(raw); }
#else
        if (const auto* raw = std::getenv("EAWR_PROFILE_GALACTIC_AI_REPORT")) path = raw;
#endif
        static_cast<void>(write_ai_stats_report(path));
    } catch (...) {}
}

} // namespace eawr::gc_profile
