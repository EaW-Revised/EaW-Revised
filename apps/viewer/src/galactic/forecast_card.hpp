#pragma once

#include "eawr/campaign/forecast_display.hpp"
#include "battle_dialog_model.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace eawr::viewer::galactic {

// Mount once. A missing component is diagnosed here, never by the frame loop.
template<class Lookup, class Note>
inline void resolve_forecast_piece(std::string& value, const std::string& fallback, Lookup lookup, Note note) {
    auto name = lookup(value);
    if (name.empty()) {
        note(value);
        name = lookup(fallback);
    }
    value = std::move(name);
}

struct ForecastInterval {
    int solid{}, end{};
};

// Round outwards. A clipped interval can accidentally become symmetric. In that case
// move its free edge by one pixel, never the truth or a marker at the truth.
[[nodiscard]] inline ForecastInterval forecast_interval(double share, std::uint64_t conflict, int width, int half_pp) {
    const auto bucket = (static_cast<std::uint32_t>(conflict) * 2654435761U) >> 29;
    const auto half = half_pp * 0.01;
    const auto shift = (bucket >= 4 ? half : -half) * (2 + bucket % 4) / 8;
    const auto truth = std::clamp(share, 0.0, 1.0) * width;
    int lo = std::max(0, static_cast<int>(std::floor(truth + (shift - half) * width)));
    int hi = std::min(width, static_cast<int>(std::ceil(truth + (shift + half) * width)));
    if (std::abs(lo + hi - 2 * truth) < 0.000001) {
        if (hi < width) ++hi;
        else if (lo > 0) --lo;
        else if (hi > 2) --hi;
    }
    return {lo, hi};
}

// This projection never reads the solver's enemy roster. The caller supplies only
// the cells admitted by the same observer as the galaxy's fleet popup.
struct ForecastDisclosure {
    bool hidden{}, partial{};
    std::size_t cells{};
    int population{};
    campaign::ForecastText comment{}, losses{};
    friend bool operator==(const ForecastDisclosure&, const ForecastDisclosure&) = default;
};

[[nodiscard]] inline ForecastDisclosure forecast_disclosure(const BattleDialogView& view,
    const campaign::ForecastDisplay& skin) {
    ForecastDisclosure result;
    result.hidden = true;
    if (!view.forecast || skin.enemy_types != "map" || view.opposition.empty()) return result;
    result.cells = view.opposition.size();
    result.hidden = view.incomplete_intel || std::any_of(view.opposition.begin(), view.opposition.end(),
        [](const auto& cell) { return cell.anonymous; });
    // Knowing a base level grants no intelligence about orbiting ships.
    result.partial = result.hidden && std::any_of(view.opposition.begin(), view.opposition.end(),
        [](const auto& cell) { return !cell.station && !cell.anonymous; });
    if (result.hidden) result.population = view.opposing_population;
    else {
        result.comment = view.forecast->comment;
        result.losses = view.forecast->enemy.losses;
    }
    return result;
}

// Keep the full shaped text, including a wide mod face, inside the assigned row.
[[nodiscard]] inline float forecast_label_scale(float width, float height, float text_width, float text_height) {
    return std::min({1.0F, width / std::max(1.0F, text_width), height / std::max(1.0F, text_height)});
}

template<class Cells>
[[nodiscard]] inline std::size_t forecast_unit_count(const Cells& cells) {
    std::size_t total{};
    for (const auto& cell : cells) if (!cell.station) total += cell.count;
    return total;
}

struct ForecastGrid {
    std::size_t shown{}, omitted{}, rows{};
};

[[nodiscard]] inline ForecastGrid forecast_grid(std::size_t total, const campaign::ForecastDisplay& skin) {
    const auto columns = static_cast<std::size_t>(skin.cells_across);
    const auto capacity = columns * static_cast<std::size_t>(skin.visible_rows);
    const auto shown = total > capacity ? capacity - 1 : total;
    return {shown, total - shown, std::max<std::size_t>(1, (std::min(total, capacity) + columns - 1) / columns)};
}

[[nodiscard]] inline float forecast_scale(const campaign::ForecastDisplay& skin, float width, float height,
    float available, float card_height) {
    const auto inset = static_cast<float>(skin.safe_inset);
    return std::max(0.01F, std::min({std::max(height / skin.reference_height, skin.min_scale_percent * .01F),
        (width - inset * 2) / skin.width, (available - inset) / card_height}));
}

inline void refresh_drawn_forecast(campaign::ForecastTicket& drawn, const BattleDialogView& previous,
    const BattleDialogView& current) {
    if (current.conflict != previous.conflict || current.phase != previous.phase ||
        current.single_button != previous.single_button || current.join != previous.join ||
        current.join_waiting != previous.join_waiting || current.passive != previous.passive ||
        current.response_revision != previous.response_revision || !current.forecast) drawn.reset();
}

struct ForecastHover {
    double elapsed{}, opacity{};
    bool hovered{}, open{};
    void advance(bool inside, double delta_ms, const campaign::ForecastDisplay& skin, bool menu_open = false) {
        if (menu_open) { *this = {}; return; }
        if (hovered != inside) { hovered = inside; elapsed = 0; }
        elapsed += delta_ms;
        if (elapsed >= (inside ? skin.open_ms : skin.close_ms)) open = inside;
        const int fade = open ? skin.fade_in_ms : skin.fade_out_ms;
        const double step = fade ? delta_ms / fade : 1;
        opacity = std::clamp(opacity + (open ? step : -step), 0.0, 1.0);
    }
};

} // namespace eawr::viewer::galactic
