#include "perf_overlay_view.hpp"
#include "build_label.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/presentation/render_categories.hpp"

#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/theme_db.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

using namespace godot;

namespace eawr::presentation::godot_backend {
namespace {

namespace model = presentation::ui;

// The graph's columns cover the model's five-second window; the model keeps the worst sample of
// each, so a one-frame spike stays one visible bar.
constexpr std::size_t graph_columns = 150;

const Color good_colour(0.35F, 0.95F, 0.45F, 1.0F);
const Color warn_colour(1.0F, 0.75F, 0.2F, 1.0F);
const Color bad_colour(1.0F, 0.3F, 0.25F, 1.0F);
const Color text_colour(0.95F, 0.95F, 0.95F, 1.0F);
const Color dim_colour(0.7F, 0.72F, 0.75F, 1.0F);

// A tick rate is on target within 10% of what the speed setting asks for, late down to 60%.
[[nodiscard]] Color rate_colour(const double measured, const double nominal) {
    if (nominal <= 0.0 || measured >= nominal * 0.9) return good_colour;
    return measured >= nominal * 0.6 ? warn_colour : bad_colour;
}

[[nodiscard]] String format(const char* pattern, ...) {
    char buffer[96];
    va_list arguments;
    va_start(arguments, pattern);
    std::vsnprintf(buffer, sizeof(buffer), pattern, arguments);
    va_end(arguments);
    return String(buffer);
}

// A tick or frame is comfortable within half of its budget, late up to the budget, over it after.
[[nodiscard]] Color cost_colour(const double ms) {
    if (ms <= model::perf_frame_budget_ms + 0.5) return good_colour;
    return ms <= model::perf_tick_budget_ms + 0.5 ? warn_colour : bad_colour;
}

// One row of the diagnostics section: its text and colour.
struct DiagRow final {
    String text;
    Color colour;
};

// Splits `text` at spaces into at most `max_lines` lines no wider than `width` (the last line is cut with no ellipsis).
void wrap_rows(std::vector<DiagRow>& rows, const std::string& text, const Ref<Font>& font, const int size, const float width,
               const std::size_t max_lines, const Color& colour) {
    std::size_t lines = 0;
    std::string line;
    const auto flush = [&] {
        if (line.empty()) return;
        rows.push_back({String::utf8(line.c_str()), colour});
        line.clear();
        ++lines;
    };
    std::size_t at = 0;
    while (at < text.size() && lines < max_lines) {
        const std::size_t end = text.find(' ', at);
        const std::string word = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? text.size() : end + 1;
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && font->get_string_size(String::utf8(candidate.c_str()), HORIZONTAL_ALIGNMENT_LEFT, -1, size).x > width) {
            flush();
            if (lines >= max_lines) return;
            line = word;
        } else {
            line = candidate;
        }
    }
    if (lines < max_lines) flush();
}

[[nodiscard]] Color verdict_colour(const core::perf_diag::VerdictKind kind) {
    using core::perf_diag::VerdictKind;
    switch (kind) {
    case VerdictKind::ok: return good_colour;
    case VerdictKind::idle: return dim_colour;
    case VerdictKind::unknown: return warn_colour;
    default: return bad_colour;
    }
}

// The VERDICT, HITCHES and PATTERN rows of the F3 view (#8058 P4); empty without a hub view.
[[nodiscard]] std::vector<DiagRow> diag_rows(const core::perf_diag::HubView* view, const Ref<Font>& font, const int size,
                                             const float width) {
    std::vector<DiagRow> rows;
    if (view == nullptr) return rows;
    wrap_rows(rows, "VERDICT " + view->verdict_line, font, size, width, 3, verdict_colour(view->verdict.kind));
    if (!view->inputs_line.empty()) wrap_rows(rows, view->inputs_line, font, size, width, 2, dim_colour);
    char count[96];
    std::snprintf(count, sizeof count, "HITCHES tick %llu  frame %llu", static_cast<unsigned long long>(view->tick_hitches),
                  static_cast<unsigned long long>(view->frame_hitches));
    rows.push_back({String(count), text_colour});
    if (view->hitches.empty()) rows.push_back({String("none yet"), dim_colour});
    for (const auto& hitch : view->hitches) wrap_rows(rows, hitch.text, font, size, width, 2, warn_colour);
    if (view->sim_pattern.empty() && view->frame_pattern.empty()) {
        rows.push_back({String("PATTERN none yet (needs five hitches)"), dim_colour});
    } else {
        if (!view->sim_pattern.empty()) wrap_rows(rows, "sim " + view->sim_pattern, font, size, width, 3, text_colour);
        if (!view->frame_pattern.empty()) wrap_rows(rows, "render " + view->frame_pattern, font, size, width, 3, text_colour);
    }
    return rows;
}

[[nodiscard]] Color fps_colour(const double fps) {
    if (fps >= 55.0) return good_colour;
    return fps >= 28.0 ? warn_colour : bad_colour;
}

template <std::size_t N>
[[nodiscard]] double nice_scale(const double worst, const std::array<double, N>& steps) {
    for (const double step : steps) {
        if (worst <= step) return step;
    }
    return steps.back();
}

constexpr std::array<double, 7> frame_scales{20.0, 40.0, 80.0, 160.0, 320.0, 640.0, 1280.0};
constexpr std::array<double, 10> tick_scales{2.0, 5.0, 10.0, 20.0, 40.0, 80.0, 160.0, 320.0, 640.0, 1280.0};

} // namespace

EawrPerfOverlay::EawrPerfOverlay() {
    set_mouse_filter(MOUSE_FILTER_IGNORE);
    set_focus_mode(FOCUS_NONE);
    set_anchors_and_offsets_preset(PRESET_FULL_RECT);
    set_visible(false);
}

void EawrPerfOverlay::setup(Ref<Font> font, std::string face) {
    font_ = std::move(font);
    face_ = std::move(face);
}

void EawrPerfOverlay::set_shown(const bool shown) {
    if (shown_ == shown) return;
    shown_ = shown;
    ++toggles_;
    set_visible(shown);
    if (shown) {
        // A hidden spell records nothing: start from a fresh window.
        stats_ = model::PerfStats();
        last_frame_.reset();
        since_refresh_ = 1.0;
        since_redraw_ = 1.0;
        rebase_ = true;
        text_summary_ = {};
        cost_sum_ms_ = cost_max_ms_ = 0.0;
        cost_samples_ = 0;
        queue_redraw();
    }
}

void EawrPerfOverlay::set_clock(const double speed_factor, const double nominal_ticks_per_second, const bool paused) {
    clock_known_ = true;
    clock_paused_ = paused;
    speed_factor_ = speed_factor;
    nominal_tps_ = nominal_ticks_per_second;
}

void EawrPerfOverlay::frame(const std::vector<model::PerfTick>& ticks, const std::optional<std::size_t> visible_units,
                            const bool tick_source) {
    if (!shown_) return;
    const auto start = Clock::now();
    const double seconds = last_frame_ ? std::chrono::duration<double>(start - *last_frame_).count() : 0.0;
    last_frame_ = start;
    rebase_ = false;
    if (seconds > 0.0) stats_.record_frame(seconds);
    for (const model::PerfTick& tick : ticks) stats_.record_tick(tick);
    tick_source_ = tick_source;
    visible_units_ = visible_units;
    since_refresh_ += seconds;
    if (since_refresh_ >= 0.1) {
        since_refresh_ = 0.0;
        refresh_text();
    }
    // The canvas keeps the last draw commands, so the panel is rebuilt at 20 Hz, not every frame:
    // its columns are 33 ms wide, and the model keeps each column's worst sample.
    since_redraw_ += seconds;
    if (since_redraw_ >= 0.05) {
        since_redraw_ = 0.0;
        queue_redraw();
    }
    frame_cost_ms_ = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    // Every shown frame is one sample; a redraw adds its cost on top.
    cost_sum_ms_ += frame_cost_ms_;
    cost_max_ms_ = std::max(cost_max_ms_, frame_cost_ms_);
    ++cost_samples_;
}

void EawrPerfOverlay::refresh_text() {
    text_summary_ = stats_.summary();
    if (RenderingServer* server = RenderingServer::get_singleton()) {
        draw_calls_ = static_cast<std::uint64_t>(server->get_rendering_info(RenderingServer::RENDERING_INFO_TOTAL_DRAW_CALLS_IN_FRAME));
    }
}

void EawrPerfOverlay::_notification(const int what) {
    if (what != NOTIFICATION_DRAW || !shown_) return;
    const auto start = Clock::now();
    draw_overlay();
    const double drawn = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    cost_sum_ms_ += drawn;
    cost_max_ms_ = std::max(cost_max_ms_, frame_cost_ms_ + drawn);
}

void EawrPerfOverlay::draw_overlay() {
    const Vector2 view = get_size();
    Ref<Font> font = font_.is_valid() ? font_ : ThemeDB::get_singleton()->get_fallback_font();
    if (font.is_null() || view.y <= 0.0F) return;
    // 13 px at 720 lines, 39 px at 2160 (4K): the panel grows with the view.
    const int big = std::clamp(static_cast<int>(std::lround(view.y / 720.0F * 13.0F)), 12, 48);
    const int small = std::max(10, static_cast<int>(std::lround(static_cast<float>(big) * 0.8F)));
    font_size_ = big;
    const auto unit = static_cast<float>(big);
    const float margin = unit * 0.6F;
    const float pad = unit * 0.6F;
    const float width = unit * 22.0F;
    const float graph_height = unit * 3.4F;
    const float gap = unit * 0.5F;
    const float big_row = font->get_height(big) * 1.05F;
    const float small_row = font->get_height(small) * 1.05F;
    const std::vector<DiagRow> diag = diag_rows(diag_, font, small, width - 2.0F * pad);
    // The degraded-route hint is built once per frame and used for both the panel height and the row.
    const std::string route_hint = network_ ? model::net_route_hint(*network_) : std::string();
    const float height = pad * 2.0F + (big_row + small_row + graph_height + gap) * 2.0F + small_row + small_row + small_row + small_row + small_row
        + (tick_source_ ? small_row : 0.0F) + big_row
        + (network_ ? small_row * static_cast<float>(4 + 2 * network_->peers.size() + (route_hint.empty() ? 0 : 1)
            + (network_->input_delay_ticks ? 1 + network_->peers.size() : 0)) + gap : 0.0F)
        + (degradation_.empty() ? 0.0F : small_row)
        + (diag.empty() ? 0.0F : small_row * static_cast<float>(diag.size()) + gap)
        + (render_categories::enabled ? small_row * 5.0F : 0.0F);

    panel_rect_ = Rect2(margin, margin, width, height);
    draw_rect(panel_rect_, Color(0.0F, 0.0F, 0.0F, 0.62F), true);
    draw_rect(panel_rect_, Color(1.0F, 1.0F, 1.0F, 0.18F), false, 1.0F);

    const float left = margin + pad;
    const float inner = width - 2.0F * pad;
    float y = margin + pad;
    const auto text = [&](const String& value, const int size, const Color& colour, const HorizontalAlignment align) {
        draw_string(font, Vector2(left, y + font->get_ascent(size)), value, align, inner, size, colour);
    };
    const auto graph = [&](const std::vector<float>& values, const double scale) {
        const Rect2 box(left, y, inner, graph_height);
        draw_rect(box, Color(1.0F, 1.0F, 1.0F, 0.06F), true);
        for (const double reference : {model::perf_frame_budget_ms, model::perf_tick_budget_ms}) {
            if (reference >= scale) continue;
            const float line = box.position.y + box.size.y * (1.0F - static_cast<float>(reference / scale));
            draw_line(Vector2(box.position.x, line), Vector2(box.position.x + box.size.x, line),
                      Color(1.0F, 1.0F, 1.0F, 0.28F), 1.0F);
        }
        const float column = box.size.x / static_cast<float>(values.size());
        PackedVector2Array points;
        PackedColorArray colours;
        for (std::size_t index = 0; index < values.size(); ++index) {
            const float value = values[index];
            if (value <= 0.0F) continue;
            const float bar = std::max(1.0F, box.size.y * std::min(1.0F, static_cast<float>(value / scale)));
            const float x = box.position.x + (static_cast<float>(index) + 0.5F) * column;
            points.push_back(Vector2(x, box.position.y + box.size.y));
            points.push_back(Vector2(x, box.position.y + box.size.y - bar));
            colours.push_back(cost_colour(value));
        }
        if (colours.size() > 0) draw_multiline_colors(points, colours, std::max(1.0F, column));
        draw_string(font, Vector2(box.position.x + 3.0F, box.position.y + font->get_ascent(small)),
                    format("%.0f ms", scale), HORIZONTAL_ALIGNMENT_LEFT, -1.0F, small, Color(1.0F, 1.0F, 1.0F, 0.55F));
    };

    const model::PerfSummary& now = text_summary_;
    // Frames.
    text(format("%.0f FPS", now.fps), big, fps_colour(now.fps), HORIZONTAL_ALIGNMENT_LEFT);
    text(format("%.1f ms", now.frame_ms), big, cost_colour(now.frame_ms), HORIZONTAL_ALIGNMENT_RIGHT);
    y += big_row;
    text(format("avg %.1f ms", now.frame_avg_ms), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
    text(format("worst %.1f ms / 5 s", now.frame_worst_ms), small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
    y += small_row;
    graph(stats_.frame_graph(graph_columns), nice_scale(now.frame_worst_ms, frame_scales));
    y += graph_height + gap;
    // The simulation's tick rate against what the speed setting asks for.
    if (tick_source_) {
        const bool running = !clock_known_ || !clock_paused_;
        text(format("TICKS/S %.0f", now.ticks_per_second), big,
             running && clock_known_ ? rate_colour(now.ticks_per_second, nominal_tps_) : text_colour, HORIZONTAL_ALIGNMENT_LEFT);
        if (clock_known_) {
            text(clock_paused_ ? String("paused") : format("speed x%.2f = %.0f/s", speed_factor_, nominal_tps_), small, dim_colour,
                 HORIZONTAL_ALIGNMENT_RIGHT);
        }
    } else {
        text("TICKS/S", big, text_colour, HORIZONTAL_ALIGNMENT_LEFT);
        text("no live session", small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
    }
    y += big_row;
    // The simulation's tick cost.
    text("Sim tick", big, text_colour, HORIZONTAL_ALIGNMENT_LEFT);
    if (tick_source_ && now.tick) {
        text(format("%.2f ms", now.tick->total_ms), big, cost_colour(now.tick->total_ms), HORIZONTAL_ALIGNMENT_RIGHT);
    } else {
        text(tick_source_ ? "waiting" : "no live session", small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
    }
    y += big_row;
    text(format("avg %.2f ms", now.tick_avg_ms), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
    text(format("worst %.2f ms / 5 s", now.tick_worst_ms), small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
    y += small_row;
    if (tick_source_) {
        String phases;
        if (now.tick) {
            for (const model::PerfPhase& phase : now.tick->phases) {
                if (!phases.is_empty()) phases += "  ";
                phases += String(phase.name.c_str()) + format(" %.2f", phase.ms);
            }
        }
        text(phases, small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
        y += small_row;
    }
    graph(stats_.tick_graph(graph_columns), nice_scale(now.tick_worst_ms, tick_scales));
    y += graph_height + gap;
    // #8058 P4: verdict, hitches and pattern, read from the diagnostics hub (developer view only).
    for (const DiagRow& row : diag) {
        text(row.text, small, row.colour, HORIZONTAL_ALIGNMENT_LEFT);
        y += small_row;
    }
    if (!diag.empty()) y += gap;
    // #4043: network section, the verdict first.
    if (network_) {
        const model::NetVerdict verdict = model::net_verdict(*network_);
        text(String("Network"), small, text_colour, HORIZONTAL_ALIGNMENT_LEFT);
        text(String(verdict.text.c_str()), small,
             verdict.blame == model::NetBlame::network ? bad_colour : verdict.blame == model::NetBlame::game ? warn_colour : good_colour,
             HORIZONTAL_ALIGNMENT_RIGHT);
        y += small_row;
        const model::NetStallSnapshot& stall = network_->stall;
        text(format("wait/s B%u Q%u H%u T%u O%u", stall.stalls_by_kind[0], stall.stalls_by_kind[1], stall.stalls_by_kind[2],
                    stall.stalls_by_kind[3], stall.stalls_by_kind[4]), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
        text(format("poll max %.1f ms", network_->max_poll_gap_ms), small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
        y += small_row;
        text(format("stalls %u/s  %llu ms/s", stall.stalls_last_second, static_cast<unsigned long long>(stall.stalled_ms_last_second)),
             small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
        text(format("longest %llu ms / 10 s", static_cast<unsigned long long>(stall.longest_ms_10s)), small, dim_colour,
             HORIZONTAL_ALIGNMENT_RIGHT);
        y += small_row;
        text(stall.waiting ? format("waiting on peer %u  %llu ms", stall.wait_peer, static_cast<unsigned long long>(stall.wait_ms))
                           : String("no input wait"),
             small, stall.waiting ? warn_colour : dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
        y += small_row;
        if (network_->input_delay_ticks) {
            text(format("lead %llu ticks  delay %.0f ms", static_cast<unsigned long long>(network_->lead_ticks),
                        static_cast<double>(network_->input_delay_ticks) * 1000.0 / 30.0), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
            text(format("seat %u tick %.1f ms", network_->seat, network_->local_tick_ms), small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
            y += small_row;
        }
        for (const model::NetPeerLink& peer : network_->peers) {
            text(format("peer %u", peer.peer), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
            text(peer.measured ? format("rtt %.0f  jitter %.0f  loss %.1f%%", peer.rtt_ms, peer.jitter_ms, peer.loss_pct)
                               : String("rtt -"),
                 small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
            y += small_row;
            if (network_->input_delay_ticks) {
                text(peer.input_tick_ms > 0.0 ? format("input tick %.1f ms", peer.input_tick_ms) : String("input tick unmeasured / stopped"),
                     small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
                text(peer.receipt_samples ? format("recv avg/max %.1f/%.1f ms", peer.receipt_avg_ms, peer.receipt_max_ms) : String("recv age unmeasured"),
                     small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
                y += small_row;
            }
            // How the link is carried: direct, relayed (and by whom) or not known yet.
            text(String("route"), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
            text(String(model::net_route_text(peer.route)), small,
                 peer.route == model::NetRoute::unknown || peer.route == model::NetRoute::direct ? dim_colour : warn_colour,
                 HORIZONTAL_ALIGNMENT_RIGHT);
            y += small_row;
        }
        // A relayed link that has been lossy for a while: say so, and on which relay (observation only).
        if (!route_hint.empty()) {
            text(String::utf8(route_hint.c_str()), small, warn_colour, HORIZONTAL_ALIGNMENT_LEFT);
            y += small_row;
        }
        y += gap;
    }
    // #6846: what the session has degraded so far (the ledger's line); no row when nothing is.
    if (!degradation_.empty()) {
        text(String::utf8(degradation_.c_str()), small, warn_colour, HORIZONTAL_ALIGNMENT_LEFT);
        y += small_row;
    }
    // Render counts, and the overlay's own cost.
    text(format("draw calls %llu", static_cast<unsigned long long>(draw_calls_)), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
    text(visible_units_ ? format("units %zu", *visible_units_) : String("units -"), small, dim_colour,
         HORIZONTAL_ALIGNMENT_RIGHT);
    y += small_row;
    const double average = cost_samples_ > 0 ? cost_sum_ms_ / static_cast<double>(cost_samples_) : 0.0;
    if (render_categories::enabled) {
        const auto& sample = render_categories::latest;
        text(format("draw V/S/UI %llu/%llu/%llu", static_cast<unsigned long long>(sample.viewport_draws[0]),
            static_cast<unsigned long long>(sample.viewport_draws[1]), static_cast<unsigned long long>(sample.viewport_draws[2])),
            small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
        y += small_row;
        for (std::size_t pair = 0; pair < 4; ++pair) {
            const auto index = pair * 2;
            const auto label = [&](const std::size_t role) {
                const auto& c = sample.roles[role];
                return format("%s S/R/C %llu/%llu/%llu", render_categories::names[role].data(),
                    static_cast<unsigned long long>(c.submitted), static_cast<unsigned long long>(c.retained),
                    static_cast<unsigned long long>(c.eligible_casters));
            };
            text(label(index), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
            if (index + 1 < render_categories::role_count) text(label(index + 1), small, dim_colour, HORIZONTAL_ALIGNMENT_RIGHT);
            y += small_row;
        }
    }
    text(String(model::overlay_viewer_row(viewer_build_type()).c_str()), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
    y += small_row;
    text(String(model::overlay_engine_row(engine_summary()).c_str()), small, dim_colour, HORIZONTAL_ALIGNMENT_LEFT);
    y += small_row;
    text(String(model::overlay_signature_row(engine_signature()).c_str()), small, engine_is_patched() ? dim_colour : bad_colour,
         HORIZONTAL_ALIGNMENT_LEFT);
    y += small_row;
    text(format("overlay %.3f ms", average), small, Color(1.0F, 1.0F, 1.0F, 0.5F), HORIZONTAL_ALIGNMENT_LEFT);
    text(format("%s hides", key_name), small, Color(1.0F, 1.0F, 1.0F, 0.5F), HORIZONTAL_ALIGNMENT_RIGHT);
}

std::string EawrPerfOverlay::report_json() const {
    const model::PerfSummary summary = stats_.summary();
    std::ostringstream output;
    output << std::fixed << std::setprecision(3);
    output << "{\"key\": \"" << key_name << "\", \"shown\": " << (shown_ ? "true" : "false")
           << ", \"toggles\": " << toggles_ << ", \"font\": \"" << face_ << "\", \"font_size\": " << font_size_
           << ", \"viewer_build\": " << core::json_quote(viewer_build_type()) << ", \"engine_build\": " << core::json_quote(engine_build_type())
           << ", \"engine_version\": " << core::json_quote(engine_version()) << ", \"engine_hash\": " << core::json_quote(engine_hash())
           << ", \"engine_signature\": " << core::json_quote(engine_signature())
           << ", \"engine_patched\": " << (engine_is_patched() ? "true" : "false")
           << ", \"frames\": " << summary.frames
           << ", \"fps\": " << summary.fps << ", \"frame_ms\": " << summary.frame_ms
           << ", \"frame_ms_avg\": " << summary.frame_avg_ms << ", \"frame_ms_worst\": " << summary.frame_worst_ms
           << ", \"tick_source\": \"" << (tick_source_ ? "live_session" : "none") << "\""
           << ", \"ticks_per_second\": " << summary.ticks_per_second
           << ", \"clock\": " << (clock_known_ ? std::string("{\"speed_factor\": ") + std::to_string(speed_factor_)
                  + ", \"nominal_ticks_per_second\": " + std::to_string(nominal_tps_)
                  + ", \"paused\": " + (clock_paused_ ? "true" : "false") + "}" : std::string("null"))
           << ", \"ticks\": " << summary.ticks << ", \"tick_ms\": " << (summary.tick ? summary.tick->total_ms : 0.0)
           << ", \"tick_ms_avg\": " << summary.tick_avg_ms << ", \"tick_ms_worst\": " << summary.tick_worst_ms
           << ", \"tick_phases\": [";
    if (summary.tick) {
        for (std::size_t index = 0; index < summary.tick->phases.size(); ++index) {
            const model::PerfPhase& phase = summary.tick->phases[index];
            output << (index == 0 ? "" : ", ") << "{\"name\": \"" << phase.name << "\", \"ms\": " << phase.ms << "}";
        }
    }
    output << "], \"diag\": " << (diag_ != nullptr ? core::perf_diag::hub_view_json(*diag_) : std::string("null"))
           << ", \"draw_calls\": " << draw_calls_ << ", \"visible_units\": ";
    if (visible_units_) output << *visible_units_;
    else output << "null";
    if (render_categories::enabled) {
        output << ", \"render_categories\": ";
        render_categories::write_json(output, render_categories::latest);
    }
    output << ", \"own_cost_ms\": {\"samples\": " << cost_samples_
           << ", \"avg\": " << (cost_samples_ > 0 ? cost_sum_ms_ / static_cast<double>(cost_samples_) : 0.0)
           << ", \"max\": " << cost_max_ms_ << "}, \"rect\": [" << panel_rect_.position.x << ", " << panel_rect_.position.y
           << ", " << panel_rect_.size.x << ", " << panel_rect_.size.y << "]}";
    return output.str();
}

} // namespace eawr::presentation::godot_backend
