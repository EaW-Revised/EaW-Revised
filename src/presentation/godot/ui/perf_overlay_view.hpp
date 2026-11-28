#pragma once

// #558: the performance overlay (docs/ui/perf-overlay.md). A dev tool drawn over the viewer's
// view, off by default: FPS and frame time with a rolling graph of the last five seconds, the
// simulation's cost per tick with the window's worst tick and its own graph, and, when the
// caller has them, the draw calls and visible units. It reads wall-clock timers only, ignores
// the pointer and never touches the simulation or its hashes. While hidden it does nothing.

#include "eawr/core/perf_diag/hub.hpp"
#include "eawr/presentation/ui/net_perf.hpp"
#include "eawr/presentation/ui/perf_stats.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/variant/color.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

class EawrPerfOverlay final : public godot::Control {
    GDCLASS(EawrPerfOverlay, godot::Control)

public:
    // The toggle key, named for the docs and the report.
    static constexpr const char* key_name = "F3";

    EawrPerfOverlay();
    // `face` names the font for the report ("engine font" when the cache had none).
    void setup(godot::Ref<godot::Font> font, std::string face);
    void set_shown(bool shown);
    [[nodiscard]] bool shown() const noexcept { return shown_; }
    // Whether the next frame() forgets the ticks before it (after a hidden spell).
    [[nodiscard]] bool wants_rebase() const noexcept { return rebase_; }

    // The session clock in effect, for the TICKS/S row: the speed factor over the 30 Hz base, the
    // tick rate that factor asks for, and whether the clock is paused. Call before frame(); never
    // called (map runs without a strategic clock) leaves the row with the measured rate only.
    void set_clock(double speed_factor, double nominal_ticks_per_second, bool paused);
    // One presented frame. `ticks` are the costs of the simulation ticks completed since the
    // last call (empty when no session runs); `visible_units` is the count the caller draws.
    void frame(const std::vector<presentation::ui::PerfTick>& ticks, std::optional<std::size_t> visible_units,
               bool tick_source);
    void _notification(int what);

    // #4043: the network section of an online or LAN match (nothing in a solo run). Drawn under the tick graph.
    void set_network(std::optional<presentation::ui::NetPerfReport> report) { network_ = std::move(report); }

    // #6846: the degradation ledger's one line (core::degradation::overlay_line), drawn as a row above the render counts.
    // Empty draws no row. The caller refreshes it (at most once a second); the overlay only shows it.
    void set_degradation(std::string line) { degradation_ = std::move(line); }

    // #8058 P4: the diagnostics hub's read-only view (verdict, hitches, pattern rows). The owner passes it while the overlay
    // is shown and null otherwise; the overlay only formats it and never reads a ring or a session itself.
    void set_diag(const core::perf_diag::HubView* view) noexcept { diag_ = view; }

    // The report's "perf_overlay" object.
    [[nodiscard]] std::string report_json() const;
    [[nodiscard]] presentation::ui::PerfSummary summary() const { return stats_.summary(); }

protected:
    static void _bind_methods() {}

private:
    using Clock = std::chrono::steady_clock;
    void draw_overlay();
    void refresh_text();

    godot::Ref<godot::Font> font_;
    std::string face_;
    bool shown_{};
    bool rebase_{true};
    bool tick_source_{};
    bool clock_known_{};
    bool clock_paused_{};
    double speed_factor_{1.0};
    double nominal_tps_{};
    std::optional<std::size_t> visible_units_;
    presentation::ui::PerfStats stats_;
    std::optional<presentation::ui::NetPerfReport> network_;
    std::string degradation_;
    const core::perf_diag::HubView* diag_{};
    std::optional<Clock::time_point> last_frame_;
    double since_refresh_{1.0};
    double since_redraw_{1.0};
    presentation::ui::PerfSummary text_summary_;
    std::uint64_t draw_calls_{};
    int font_size_{};
    godot::Rect2 panel_rect_;
    std::uint64_t toggles_{};
    // The overlay's own CPU cost per shown frame: frame() plus the draw commands built that frame.
    double cost_sum_ms_{};
    double cost_max_ms_{};
    std::uint64_t cost_samples_{};
    double frame_cost_ms_{};
};

} // namespace eawr::presentation::godot_backend
