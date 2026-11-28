#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "eawr/core/perf_diag/frame.hpp"
#include "eawr/core/perf_diag/hitch.hpp"
#include "eawr/core/perf_diag/marker.hpp"
#include "eawr/core/perf_diag/pattern.hpp"
#include "eawr/core/perf_diag/sim_feed.hpp"
#include "eawr/core/perf_diag/verdict.hpp"

namespace eawr::core::perf_diag {

// The diagnostics hub (#8058 P4): the viewer's reader of the diagnostics. SimFeed gives each reader its own ring set (the
// telemetry writer of P6 keeps the primary one, the hub the observer set), so the F3 overlay, the report fields and the
// recorder never compete for records. The hub drains every attached SimFeed's observer rings and the pushed frame data
// ONCE per pump() on one thread (the viewer's main thread, once per frame), keeps a bounded recent window, runs the P1
// hitch, pattern and verdict analysis, and offers view(): the F3 rows and the report fields (read-only, valid until the
// next pump()).
// Off (no consumer): active() is false, pump() returns at once, attached feeds' observer rings are switched off: no ring
// read, no analysis, no clock, no allocation. Write-only: nothing here is read by the simulation, a hash, a save or the
// network. Pure core (no engine, no session pointer, no session mutex); every time is an injected microsecond value.
// Words: "tick" is a simulation step, "frame" a rendered frame; the rows never mix them.

// report: a run recorded from the command line (the report carries the same lines as the overlay).
enum class Consumer : std::uint8_t { overlay = 1, report = 2 };

// One frame as the frame side hands it over. -1 marks "not measured". Same content as the writer's frame record.
struct HubFrame final {
    std::uint64_t frame{};
    std::uint64_t wall_us{};      // steady_clock microseconds at the end of the frame
    float frame_ms{};             // entry to entry
    float main_ms{-1.0F};         // our own main-thread work (limiter sleeps excluded)
    float render_cpu_ms{-1.0F};
    float gpu_ms{-1.0F};
    float ui_lock_ms{};           // waited for the session mutex
    std::uint16_t flags{};        // frame_flag_* of frame.hpp
    std::uint16_t reserved{};
};
static_assert(sizeof(HubFrame) == 40);

// What the rows show, one value per pump() that changed it.
struct HubHitchLine final {
    HitchKind kind{HitchKind::tick};
    std::uint64_t number{};   // tick or frame
    std::uint64_t wall_us{};
    float total_ms{};
    float median_ms{};
    std::string phase;        // dominant tick phase or frame part ("" when none)
    float phase_excess_ms{};
    std::string text;         // "tick 1234: 31.0 ms (median 4.2), command-source +26.0 ms [autosave]"
};

struct HubView final {
    bool has_source{};            // a session is attached and has produced a tick
    std::string source;           // label of the session the view describes ("tactical", "galactic", ...)
    bool has_frame_data{};
    WindowStats stats{};          // the verdict's inputs
    Verdict verdict{};
    std::string verdict_line{"idle"};
    std::string inputs_line;      // "tick 4.1/33.3 ms, frame 9.8 (main 3.1 render 6.0 gpu 8.2) lock 0.0/0.1 ms"
    std::vector<HubHitchLine> hitches;   // newest first, at most hitch_rows
    std::string sim_pattern;      // "pattern: ..." for the tick series ("" while fewer than DiagHub::min_pattern_hitches)
    std::string frame_pattern;    // the same over frames ("every N frames")
    std::uint64_t tick_hitches{}, frame_hitches{};
    std::uint64_t dropped{};      // ring records lost before the hub drained them
    std::uint64_t ticks_seen{}, frames_seen{};
    std::uint64_t switches{};    // idle <-> active changes of the hub so far (a steady view shows 1 or 2)
};

class DiagHub final {
public:
    static constexpr std::size_t hitch_rows = 3;
    static constexpr std::int64_t window_us = 5'000'000;
    static constexpr std::int64_t evaluate_every_us = 1'000'000;
    static constexpr std::size_t max_sources = 4;
    static constexpr std::size_t max_owners = 4;
    // PatternAnalyzer returns nothing below this many hitches (PatternThresholds::min_occurrences + 1).
    static constexpr std::size_t min_pattern_hitches = PatternThresholds{}.min_occurrences + 1;
    // The galactic session's fine phase for the sim thread waiting on the async AI lane (core/gc_profile.hpp names it).
    static constexpr std::string_view lane_wait_phase = "ai_lane_wait";

    DiagHub() = default;
    DiagHub(const DiagHub&) = delete;
    DiagHub& operator=(const DiagHub&) = delete;

    // The frame side (FrameDiag) is switched with the hub: called with true when the first consumer arrives and false
    // when the last one leaves. The hub never reads the engine itself.
    void set_on_active(void (*hook)(void*, bool), void* context = nullptr) noexcept {
        on_active_ = hook;
        on_active_context_ = context;
    }

    // --- policy (main thread) ---
    // Several views can be alive at once (the galaxy view and the battle it started): each states its own wish under its
    // own owner id (< max_owners), and a consumer is on while ANY owner wants it. One owner switching off therefore never
    // overrides another owner that still wants the hub (the hub is only switched when the combined wish changes).
    void request(const Consumer who, const bool on, std::size_t owner = 0) {
        reap();
        if (owner >= max_owners) owner = 0;
        std::uint8_t& wish = wishes_[owner];
        if (on) wish = static_cast<std::uint8_t>(wish | static_cast<std::uint8_t>(who));
        else wish = static_cast<std::uint8_t>(wish & ~static_cast<std::uint8_t>(who));
        const std::uint8_t before = mask_;
        mask_ = 0;
        for (const std::uint8_t w : wishes_) mask_ = static_cast<std::uint8_t>(mask_ | w);
        if ((before != 0) == (mask_ != 0)) return;
        ++switches_;
        for (Source& source : sources_)
            if (source.feed != nullptr) switch_observer(source, mask_ != 0);
        if (mask_ == 0) {
            for (Source& source : sources_) source.reset();
            frames_.clear(); frame_markers_.clear(); frame_window_.clear(); frame_lines_.clear(); frame_samples_.clear();
            frame_detector_ = FrameHitchDetector{};
            part_medians_ = {};
            frame_hitch_total_ = frames_seen_ = 0;
            have_evaluated_ = new_hitch_ = false;
            view_ = {};
        }
        if (on_active_) on_active_(on_active_context_, mask_ != 0);
    }
    [[nodiscard]] bool active() const noexcept { return mask_ != 0; }
    [[nodiscard]] bool wants(const Consumer who) const noexcept { return (mask_ & static_cast<std::uint8_t>(who)) != 0; }
    // What one owner asked for (the host compares it with the wish to skip a call).
    [[nodiscard]] bool wished(const Consumer who, const std::size_t owner) const noexcept {
        return owner < max_owners && (wishes_[owner] & static_cast<std::uint8_t>(who)) != 0;
    }
    // How many times the hub went from idle to active or back (a view that fights over the request shows up here).
    [[nodiscard]] std::uint64_t switches() const noexcept { return switches_; }

    // Session start. The feed is enabled only while a consumer is on; returns the source token (> 0; -1 when full).
    int attach_sim(SimFeed& feed, const std::string_view label) {
        reap();
        for (std::size_t i = 0; i < sources_.size(); ++i) {
            if (sources_[i].feed != nullptr) continue;
            sources_[i].reset();
            sources_[i].feed = &feed;
            sources_[i].life = feed.life();
            sources_[i].label = std::string(label);
            sources_[i].attach_order = ++attach_counter_;
            if (mask_ != 0) switch_observer(sources_[i], true);
            new_hitch_ = true; // the next pump re-evaluates at once
            return static_cast<int>(sources_[i].attach_order); // a token, never reused: a stale detach cannot hit a newer source
        }
        return -1;
    }
    // Session stop, BEFORE the session is destroyed: one last drain, then the feed is switched off and forgotten.
    void detach_sim(const int source) {
        reap();
        if (source <= 0) return;
        std::size_t slot = 0;
        while (slot < sources_.size() && (sources_[slot].feed == nullptr || sources_[slot].attach_order != static_cast<std::uint64_t>(source))) ++slot;
        if (slot == sources_.size()) return;
        Source& s = sources_[slot];
        if (mask_ != 0) {
            drain(s);
            s.flush_pending(true);
        }
        switch_observer(s, false);
        s.feed = nullptr;
        s.life.reset();
        s.reset();
        if (view_.source == s.label) view_.has_source = false;
        new_hitch_ = true;
    }
    // Whether the source of this token is still attached and its session alive (a dead one is forgotten here).
    [[nodiscard]] bool attached(const int token) noexcept {
        reap();
        for (const Source& s : sources_)
            if (s.feed != nullptr && s.attach_order == static_cast<std::uint64_t>(token)) return true;
        return false;
    }
    [[nodiscard]] std::size_t attached() const noexcept {
        std::size_t n = 0;
        for (const Source& s : sources_) n += s.feed != nullptr ? 1 : 0;
        return n;
    }

    // --- frame side producers (the pump thread) ---
    void push_frame(const HubFrame& frame) {
        if (mask_ == 0) return;
        if (frames_.size() >= 4096) frames_.erase(frames_.begin(), frames_.begin() + 2048); // nobody pumps: stay bounded
        frames_.push_back(frame);
    }
    void push_frame_marker(const Marker& marker) {
        if (mask_ == 0) return;
        frame_markers_.push_back(marker);
        if (frame_markers_.size() > 64) frame_markers_.pop_front();
    }

    // --- the one drain (the pump thread, once per frame) ---
    void pump(const std::uint64_t now_us) {
        if (mask_ == 0) return;
        reap();
        for (std::size_t i = 0; i < sources_.size(); ++i)
            if (sources_[i].feed != nullptr) drain(sources_[i]);
        for (const HubFrame& frame : frames_) observe_frame(frame);
        frames_.clear();
        for (Source& s : sources_) s.flush_pending(false);
        if (have_evaluated_ && static_cast<std::int64_t>(now_us - last_eval_us_) < evaluate_every_us && !new_hitch_) return;
        evaluate(now_us);
    }

    [[nodiscard]] const HubView& view() const noexcept { return view_; }

private:
    struct TickWin final {
        std::uint64_t wall_us{};
        float total_ms{}, lock_ms{}, cpu{-1.0F}, interval_ms{};
        PhaseId top{no_phase};
        float top_ms{};
        float lane_ms{};   // the sim thread's wait for the async AI lane in this tick (the "ai_lane_wait" phase)
    };
    struct PendingHitch final {
        HitchRecord record;
        std::uint64_t ready_at_tick{};
    };
    struct Source final {
        SimFeed* feed{};
        std::weak_ptr<std::atomic<bool>> life;
        std::string label;
        std::uint64_t attach_order{};
        TickHitchDetector detector;
        std::unique_ptr<PhaseExcessTracker<256>> tracker; // about half a megabyte: on the heap, made on the first tick
        std::deque<TickWin> ticks;
        std::deque<Marker> markers;
        std::deque<PendingHitch> pending;
        std::vector<PatternSample> samples;       // newest hitches, at most PatternAnalyzer::max_hitches
        std::vector<HubHitchLine> lines;          // newest last, bounded
        std::vector<PhaseSample> scratch;
        PhaseRecord carry{};
        bool have_carry{};
        bool lane_seen{};   // a tick carried the async AI lane wait phase (fine phases): the wait is measured
        std::uint64_t newest_tick{}, total_hitches{}, ticks_seen{};
        std::uint64_t newest_wall{};
        float last_interval{33.3F};
        HitchMode mode{HitchMode::tactical_space};
        bool seen_tick{};

        Source() = default; // not an aggregate: the detectors have explicit constructors
        void reset() {
            detector = TickHitchDetector{};
            tracker.reset();
            ticks.clear(); markers.clear(); pending.clear(); samples.clear(); lines.clear(); scratch.clear();
            have_carry = false;
            newest_tick = total_hitches = ticks_seen = newest_wall = 0;
            seen_tick = false;
            lane_seen = false;
        }
        void flush_pending(const bool all) {
            while (!pending.empty() && (all || pending.front().ready_at_tick <= newest_tick)) {
                finish(pending.front().record);
                pending.pop_front();
            }
        }
        void finish(HitchRecord record) {
            for (const Marker& marker : markers) {
                const std::uint64_t d = marker.tick > record.number ? marker.tick - record.number : record.number - marker.tick;
                if (d <= 2) record.marker_mask |= marker_bit(marker.kind);
            }
            ++total_hitches;
            PatternSample sample;
            sample.tick = record.number;
            sample.wall_us = record.wall_us;
            sample.top_phase = record.top_phase;
            sample.top_excess_ms = record.top_excess_ms;
            sample.marker_mask = record.marker_mask;
            samples.push_back(sample);
            if (samples.size() > PatternAnalyzer::max_hitches) samples.erase(samples.begin());
            HubHitchLine line;
            line.kind = HitchKind::tick;
            line.number = record.number;
            line.wall_us = record.wall_us;
            line.total_ms = record.total_ms;
            line.median_ms = record.median_ms;
            line.phase_excess_ms = record.top_excess_ms;
            if (record.top_phase != no_phase) line.phase = std::string(feed != nullptr ? feed->phase_name(record.top_phase) : std::string_view{});
            line.text = hitch_text(line, record.marker_mask);
            lines.push_back(std::move(line));
            if (lines.size() > 16) lines.erase(lines.begin());
        }
    };

    // The observer ring set follows the consumers. A galactic session also gets its fine phases while the hub reads, for the
    // async AI lane wait (a coarse tick cannot tell that wait from starvation).
    static void switch_observer(Source& s, const bool on) {
        s.feed->set_observer(on);
        s.feed->set_observer_fine(on && s.label == "galactic");
    }

    // A session that ended without detaching (its feed object is gone): forget it, never touch the feed.
    void reap() noexcept {
        for (Source& s : sources_) {
            if (s.feed == nullptr) continue;
            const auto life = s.life.lock();
            if (life != nullptr && life->load(std::memory_order_acquire)) continue;
            if (view_.source == s.label) view_.has_source = false;
            s.feed = nullptr;
            s.life.reset();
            s.reset();
            new_hitch_ = true;
        }
    }

    static std::string hitch_text(const HubHitchLine& line, const std::uint64_t marker_mask) {
        char text[192];
        const bool tick = line.kind == HitchKind::tick;
        std::snprintf(text, sizeof text, "%s %llu: %.1f ms (median %.1f)", tick ? "tick" : "frame",
                      static_cast<unsigned long long>(line.number), static_cast<double>(line.total_ms),
                      static_cast<double>(line.median_ms));
        std::string out = text;
        if (!line.phase.empty()) {
            std::snprintf(text, sizeof text, ", %s +%.1f ms", line.phase.c_str(), static_cast<double>(line.phase_excess_ms));
            out += text;
        }
        for (unsigned bit = 0; bit < static_cast<unsigned>(MarkerKind::count_); ++bit) {
            if (((marker_mask >> bit) & 1U) == 0) continue;
            out += " [";
            out += marker_name(static_cast<MarkerKind>(bit));
            out += ']';
        }
        return out;
    }

    void drain(Source& s) {
        SimFeed& feed = *s.feed;
        Marker marker{};
        while (feed.observer_pop_marker(marker)) {
            s.markers.push_back(marker);
            if (s.markers.size() > 256) s.markers.pop_front();
        }
        TickRecord tick{};
        while (feed.observer_pop_tick(tick)) {
            // Phases are pushed before their tick record: take every phase up to this tick's count, skipping lost ones.
            s.scratch.clear();
            PhaseRecord phase{};
            auto take = [&](const PhaseRecord& p) {
                if (p.tick == tick.tick) s.scratch.push_back({p.id, p.ms});
            };
            if (s.have_carry) {
                s.have_carry = false;
                if (s.carry.tick == tick.tick) take(s.carry);
                else if (s.carry.tick > tick.tick) s.have_carry = true; // belongs to a later tick: keep it
            }
            while (!s.have_carry && s.scratch.size() < tick.phase_count && feed.observer_pop_phase(phase)) {
                if (phase.tick > tick.tick) { s.carry = phase; s.have_carry = true; break; }
                take(phase);
            }
            observe_tick(s, tick);
        }
    }

    void observe_tick(Source& s, const TickRecord& tick) {
        ++s.ticks_seen;
        s.seen_tick = true;
        s.newest_tick = tick.tick;
        s.newest_wall = tick.wall_us;
        s.last_interval = tick.interval_ms > 0.0F ? tick.interval_ms : s.last_interval;
        s.mode = (tick.flags & TickFlags::land) != 0 ? HitchMode::tactical_land
               : (tick.flags & TickFlags::battle) != 0 || s.label == "galactic" ? HitchMode::galactic : HitchMode::tactical_space;
        const std::span<const PhaseSample> phases{s.scratch.data(), s.scratch.size()};
        if (!s.tracker) s.tracker = std::make_unique<PhaseExcessTracker<256>>();
        const PhaseExcess top = s.tracker->top_excess(phases);
        TickObservation obs;
        obs.tick_ms = tick.total_ms;
        obs.pacing_lag_ms = tick.pacing_lag_ms;
        obs.interval_ms = tick.interval_ms;
        obs.clock_reset = (tick.flags & TickFlags::clock_reset) != 0;
        const float median = s.detector.median_ms();
        if (s.detector.observe(obs)) {
            HitchRecord record;
            record.kind = HitchKind::tick;
            record.mode = s.mode;
            record.top_phase = top.id;
            record.number = tick.tick;
            record.wall_us = tick.wall_us;
            record.total_ms = tick.total_ms;
            record.median_ms = median;
            record.top_excess_ms = top.id == no_phase ? 0.0F : top.excess_ms;
            s.pending.push_back({record, tick.tick + 2});
            new_hitch_ = true;
        }
        s.tracker->commit(phases);
        TickWin win;
        win.wall_us = tick.wall_us;
        win.total_ms = tick.total_ms;
        win.lock_ms = tick.session_lock_ms;
        win.cpu = tick.cpu_ratio;
        win.interval_ms = tick.interval_ms;
        for (const PhaseSample& p : phases) {
            if (feed_name_is_lane_wait(s, p.id)) { win.lane_ms += p.ms; s.lane_seen = true; continue; }
            if (win.top == no_phase || p.ms > win.top_ms) { win.top = p.id; win.top_ms = p.ms; }
        }
        s.ticks.push_back(win);
        while (!s.ticks.empty() && tick.wall_us > s.ticks.front().wall_us
               && static_cast<std::int64_t>(tick.wall_us - s.ticks.front().wall_us) > window_us)
            s.ticks.pop_front();
    }

    static bool feed_name_is_lane_wait(const Source& s, const PhaseId id) noexcept {
        return s.feed != nullptr && s.feed->phase_name(id) == lane_wait_phase;
    }

    static constexpr std::array<std::string_view, 4> frame_part_names{"viewer", "render-thread", "gpu", "lock-wait"};

    void observe_frame(const HubFrame& f) {
        ++frames_seen_;
        const float main_ms = f.main_ms >= 0.0F ? f.main_ms : 0.0F;
        const std::array<float, 4> parts{main_ms, f.render_cpu_ms >= 0.0F ? f.render_cpu_ms : 0.0F,
                                         f.gpu_ms >= 0.0F ? f.gpu_ms : 0.0F, f.ui_lock_ms};
        std::size_t best = 0;
        float best_excess = -1.0e9F;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            const float excess = part_medians_[i].size() < 16 ? 0.0F : parts[i] - part_medians_[i].median();
            if (excess > best_excess) { best_excess = excess; best = i; }
        }
        const float median = frame_detector_.median_ms();
        if (f.frame_ms > 0.0F && frame_detector_.observe(f.frame_ms)) {
            HubHitchLine line;
            line.kind = HitchKind::frame;
            line.number = f.frame;
            line.wall_us = f.wall_us;
            line.total_ms = f.frame_ms;
            line.median_ms = median;
            // A part is named only when it exceeded its own median; otherwise the hitch has no attributed part.
            if (best_excess > 0.0F) line.phase = std::string(frame_part_names[best]);
            line.phase_excess_ms = best_excess > 0.0F ? best_excess : 0.0F;
            std::uint64_t mask = 0;
            for (const Marker& m : frame_markers_) {
                const std::uint64_t d = m.tick > f.frame ? m.tick - f.frame : f.frame - m.tick;
                if (d <= 2) mask |= marker_bit(m.kind);
            }
            line.text = hitch_text(line, mask);
            frame_lines_.push_back(line);
            if (frame_lines_.size() > 16) frame_lines_.erase(frame_lines_.begin());
            PatternSample sample;
            sample.tick = f.frame;
            sample.wall_us = f.wall_us;
            sample.top_phase = best_excess > 0.0F ? static_cast<PhaseId>(best) : no_phase;
            sample.top_excess_ms = line.phase_excess_ms;
            sample.marker_mask = mask;
            frame_samples_.push_back(sample);
            if (frame_samples_.size() > PatternAnalyzer::max_hitches) frame_samples_.erase(frame_samples_.begin());
            ++frame_hitch_total_;
            new_hitch_ = true;
        } else if (f.frame_ms > 0.0F) {
            // Part medians follow normal frames only, so a hitch does not raise its own baseline.
        }
        if (f.frame_ms > 0.0F) {
            for (std::size_t i = 0; i < parts.size(); ++i) part_medians_[i].push(parts[i]);
        }
        frame_window_.push_back(f);
        while (!frame_window_.empty() && f.wall_us > frame_window_.front().wall_us
               && static_cast<std::int64_t>(f.wall_us - frame_window_.front().wall_us) > window_us)
            frame_window_.pop_front();
    }

    static float p95(std::vector<float>& values) {
        if (values.empty()) return 0.0F;
        std::sort(values.begin(), values.end());
        return values[std::min(values.size() - 1, static_cast<std::size_t>(static_cast<double>(values.size()) * 0.95))];
    }

    static float correlation(const std::vector<float>& a, const std::vector<float>& b) {
        const std::size_t n = std::min(a.size(), b.size());
        if (n < 3) return 0.0F;
        double ma = 0, mb = 0;
        for (std::size_t i = 0; i < n; ++i) { ma += a[i]; mb += b[i]; }
        ma /= static_cast<double>(n); mb /= static_cast<double>(n);
        double sab = 0, saa = 0, sbb = 0;
        for (std::size_t i = 0; i < n; ++i) { sab += (a[i] - ma) * (b[i] - mb); saa += (a[i] - ma) * (a[i] - ma); sbb += (b[i] - mb) * (b[i] - mb); }
        return saa <= 0.0 || sbb <= 0.0 ? 0.0F : static_cast<float>(sab / std::sqrt(saa * sbb));
    }

    // The source the view describes: the newest attached one that produced a tick.
    [[nodiscard]] Source* focus() noexcept {
        Source* best = nullptr;
        for (Source& s : sources_)
            if (s.feed != nullptr && s.seen_tick && (best == nullptr || s.attach_order > best->attach_order)) best = &s;
        return best;
    }

    void evaluate(const std::uint64_t now_us) {
        have_evaluated_ = true;
        last_eval_us_ = now_us;
        new_hitch_ = false;
        HubView view;
        view.frames_seen = frames_seen_;
        view.switches = switches_;
        view.frame_hitches = frame_hitch_total_;
        view.has_frame_data = !frame_window_.empty();
        Source* const s = focus();
        for (const Source& source : sources_)
            if (source.feed != nullptr) view.dropped += source.feed->observer_dropped();
        WindowStats stats;
        stats.idle = true;
        auto name_of = [](const Source* source) {
            return [source](const PhaseId id) { return source != nullptr && source->feed != nullptr ? source->feed->phase_name(id) : std::string_view{}; };
        };
        std::vector<float> tick_bucket(5, 0.0F), tick_n(5, 0.0F), frame_bucket(5, 0.0F), frame_n(5, 0.0F);
        if (s != nullptr && !s->ticks.empty()) {
            view.has_source = true;
            view.source = s->label;
            view.ticks_seen = s->ticks_seen;
            view.tick_hitches = s->total_hitches;
            const TickWin& last = s->ticks.back();
            const bool live = now_us <= last.wall_us || static_cast<std::int64_t>(now_us - last.wall_us) < 1'500'000;
            if (live) {
                stats.idle = false;
                std::vector<float> costs;
                double cost_sum = 0, lock_sum = 0, cpu_sum = 0, lane_sum = 0;
                std::size_t cpu_n = 0;
                bool cpu_trusted = true;
                for (const TickWin& t : s->ticks) {
                    costs.push_back(t.total_ms);
                    cost_sum += t.total_ms;
                    lock_sum += t.lock_ms;
                    lane_sum += t.lane_ms;
                    if (t.cpu >= 0.0F) { cpu_sum += t.cpu; ++cpu_n; if (t.cpu > 1.05F) cpu_trusted = false; }
                    const std::size_t bucket = std::min<std::size_t>(4, static_cast<std::size_t>(
                        static_cast<std::int64_t>(t.wall_us - s->ticks.front().wall_us) / 1'000'000));
                    tick_bucket[bucket] += t.total_ms; tick_n[bucket] += 1.0F;
                }
                const float n = static_cast<float>(costs.size());
                stats.interval_ms = s->last_interval;
                stats.mean_tick_ms = static_cast<float>(cost_sum) / n;
                stats.session_lock_ms = static_cast<float>(lock_sum) / n;
                if (s->lane_seen) stats.lane_wait_ms = static_cast<float>(lane_sum) / n;
                stats.sim_cpu = cpu_n * 2 >= costs.size() && cpu_trusted ? static_cast<float>(cpu_sum / static_cast<double>(cpu_n)) : -1.0F;
                stats.tick_p95_ms = p95(costs);
                const double span_s = static_cast<double>(s->ticks.back().wall_us - s->ticks.front().wall_us) / 1.0e6;
                const double want = 1000.0 / static_cast<double>(stats.interval_ms);
                stats.delivered_ratio = span_s > 0.5 && want > 0.0 ? static_cast<float>(std::min(1.5, static_cast<double>(s->ticks.size() - 1) / span_s / want)) : 1.0F;
                // Phase with the largest summed time among the slowest 5 % of ticks.
                std::vector<std::pair<PhaseId, float>> sums;
                for (const TickWin& t : s->ticks) {
                    if (t.total_ms < stats.tick_p95_ms || t.top == no_phase) continue;
                    auto at = std::find_if(sums.begin(), sums.end(), [&](const auto& p) { return p.first == t.top; });
                    if (at == sums.end()) sums.push_back({t.top, t.top_ms}); else at->second += t.top_ms;
                }
                for (const auto& p : sums)
                    if (stats.top_phase == no_phase || p.second > stats.top_phase_ms) { stats.top_phase = p.first; stats.top_phase_ms = p.second; }
                if (!sums.empty() && stats.top_phase != no_phase) {
                    std::size_t count = 0;
                    for (const TickWin& t : s->ticks) if (t.total_ms >= stats.tick_p95_ms && t.top == stats.top_phase) ++count;
                    if (count > 0) stats.top_phase_ms /= static_cast<float>(count);
                }
            }
        }
        if (!frame_window_.empty()) {
            std::vector<float> frames;
            double fsum = 0, msum = 0, lsum = 0;
            std::size_t stale = 0;
            std::vector<float> cpus, gpus;
            for (const HubFrame& f : frame_window_) {
                if (f.frame_ms <= 0.0F) continue;
                frames.push_back(f.frame_ms);
                fsum += f.frame_ms; msum += std::max(0.0F, f.main_ms); lsum += f.ui_lock_ms;
                if ((f.flags & frame_flag_stale) != 0U) ++stale;
                if (f.render_cpu_ms >= 0.0F) cpus.push_back(f.render_cpu_ms);
                if (f.gpu_ms >= 0.0F) gpus.push_back(f.gpu_ms);
                const std::size_t bucket = std::min<std::size_t>(4, static_cast<std::size_t>(
                    static_cast<std::int64_t>(f.wall_us - frame_window_.front().wall_us) / 1'000'000));
                frame_bucket[bucket] += f.frame_ms; frame_n[bucket] += 1.0F;
            }
            if (!frames.empty()) {
                const float n = static_cast<float>(frames.size());
                stats.mean_frame_ms = static_cast<float>(fsum) / n;
                // Frames carry only the viewer's own main-thread time: the engine's share is not measured (main_ms stays -1).
                stats.main_viewer_ms = static_cast<float>(msum) / n;
                stats.ui_lock_ms = static_cast<float>(lsum) / n;
                stats.stale_share = static_cast<float>(stale) / n;
                stats.frame_p95_ms = p95(frames);
                // Render times are per frame of the matched joins: the p95 of each series next to the frame p95.
                if (!cpus.empty()) stats.render_cpu_ms = p95(cpus);
                if (!gpus.empty()) stats.gpu_ms = p95(gpus);
                if (stats.idle && s == nullptr) stats.idle = false;
            }
        }
        if (s != nullptr && !stats.idle) {
            std::vector<float> a, b;
            for (std::size_t i = 0; i < 5; ++i)
                if (tick_n[i] > 0.0F && frame_n[i] > 0.0F) { a.push_back(tick_bucket[i] / tick_n[i]); b.push_back(frame_bucket[i] / frame_n[i]); }
            stats.cost_correlation = correlation(a, b);
            std::size_t tick_h = 0, coincident = 0;
            for (const PatternSample& h : s->samples) {
                if (static_cast<std::int64_t>(last_eval_us_ - h.wall_us) > window_us) continue;
                ++tick_h;
                for (const HubHitchLine& f : frame_lines_)
                    if (f.wall_us > h.wall_us ? f.wall_us - h.wall_us <= 20'000 : h.wall_us - f.wall_us <= 20'000) { ++coincident; break; }
            }
            stats.hitch_coincidence = tick_h == 0 ? 0.0F : static_cast<float>(coincident) / static_cast<float>(tick_h);
        }
        view.stats = stats;
        view.verdict = evaluate_verdict(stats);
        view.verdict_line = format_verdict(view.verdict, name_of(s));
        char text[256];
        std::snprintf(text, sizeof text, "tick %.1f/%.1f ms p95, frame p95 %.1f (main %.1f render %s gpu %s) lock %.1f/%.1f ms",
                      static_cast<double>(stats.tick_p95_ms), static_cast<double>(stats.interval_ms),
                      static_cast<double>(stats.frame_p95_ms), static_cast<double>(stats.main_viewer_ms),
                      fmt_opt(stats.render_cpu_ms).c_str(), fmt_opt(stats.gpu_ms).c_str(),
                      static_cast<double>(stats.session_lock_ms), static_cast<double>(stats.ui_lock_ms));
        view.inputs_line = text;
        if (stats.lane_wait_ms >= 0.0F) { // the async AI lane wait, in ms per tick, only when the phase was measured
            std::snprintf(text, sizeof text, ", AI lane wait %.1f ms/tick", static_cast<double>(stats.lane_wait_ms));
            view.inputs_line += text;
        }
        // Hitch rows: tick and frame hitches merged by wall time, newest first.
        std::vector<HubHitchLine> merged;
        if (s != nullptr) merged = s->lines;
        merged.insert(merged.end(), frame_lines_.begin(), frame_lines_.end());
        std::stable_sort(merged.begin(), merged.end(), [](const HubHitchLine& a, const HubHitchLine& b) { return a.wall_us > b.wall_us; });
        if (merged.size() > hitch_rows) merged.resize(hitch_rows);
        view.hitches = std::move(merged);
        // A pattern is read only from enough hitches (the analyzer needs one more than the occurrences of its dominant gap):
        // fewer would print "irregular" for a series that was never long enough to judge.
        if (s != nullptr && s->samples.size() >= min_pattern_hitches)
            view.sim_pattern = format_pattern(analyzer_.analyze({s->samples.data(), s->samples.size()}), name_of(s));
        if (frame_samples_.size() >= min_pattern_hitches) {
            auto frame_name = [](const PhaseId id) { return id < frame_part_names.size() ? frame_part_names[id] : std::string_view{}; };
            view.frame_pattern = format_pattern(analyzer_.analyze({frame_samples_.data(), frame_samples_.size()}), frame_name, true);
        }
        view_ = std::move(view);
    }

    static std::string fmt_opt(const float value) {
        if (value < 0.0F) return "-";
        char text[32];
        std::snprintf(text, sizeof text, "%.1f", static_cast<double>(value));
        return text;
    }

    std::uint8_t mask_{};
    std::array<std::uint8_t, max_owners> wishes_{};
    std::uint64_t switches_{};
    void (*on_active_)(void*, bool){};
    void* on_active_context_{};
    std::array<Source, max_sources> sources_{};
    std::uint64_t attach_counter_{};
    std::vector<HubFrame> frames_;
    std::deque<Marker> frame_markers_;
    std::deque<HubFrame> frame_window_;
    FrameHitchDetector frame_detector_;
    std::array<RollingMedian<256>, 4> part_medians_{};
    std::vector<HubHitchLine> frame_lines_;
    std::vector<PatternSample> frame_samples_;
    std::uint64_t frame_hitch_total_{}, frames_seen_{};
    PatternAnalyzer analyzer_;
    HubView view_;
    std::uint64_t last_eval_us_{};
    bool have_evaluated_{};
    bool new_hitch_{};
};

// The report fields (the same text the overlay shows): a JSON object, "null" while the hub never had a source or frame.
[[nodiscard]] inline std::string hub_view_json(const HubView& view) {
    const auto escape = [](const std::string& in) {
        std::string out;
        for (const char c : in) {
            if (c == '"' || c == '\\') out += '\\';
            out += (static_cast<unsigned char>(c) < 0x20) ? ' ' : c;
        }
        return out;
    };
    if (!view.has_source && !view.has_frame_data) return "null";
    std::string out = "{\"source\": \"" + escape(view.source) + "\", \"verdict\": \"" + escape(view.verdict_line)
        + "\", \"inputs\": \"" + escape(view.inputs_line) + "\", \"hitches\": [";
    for (std::size_t i = 0; i < view.hitches.size(); ++i) {
        if (i != 0) out += ", ";
        out += "\"" + escape(view.hitches[i].text) + "\"";
    }
    char text[160];
    std::snprintf(text, sizeof text, "], \"tick_hitches\": %llu, \"frame_hitches\": %llu, \"dropped\": %llu, ",
                  static_cast<unsigned long long>(view.tick_hitches), static_cast<unsigned long long>(view.frame_hitches),
                  static_cast<unsigned long long>(view.dropped));
    out += text;
    out += "\"switches\": " + std::to_string(view.switches) + ", ";
    out += "\"sim_pattern\": \"" + escape(view.sim_pattern) + "\", \"frame_pattern\": \"" + escape(view.frame_pattern) + "\"}";
    return out;
}

} // namespace eawr::core::perf_diag
