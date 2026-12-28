#pragma once

#include "eawr/presentation/ui/layout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <limits>
#include <span>
#include <tuple>
#include <vector>

namespace eawr::presentation::ui {

inline constexpr int ping_spectator_ring_segments = 24;
// Project choices, in pixels at the reference UI scale; see foc-battle-world-ui.md.
inline constexpr double ping_arrow_inset = 40.0;
inline constexpr double ping_arrow_merge_distance = 56.0;
inline constexpr std::size_t ping_arrow_edge_limit = 6;
inline constexpr double ping_arrow_reference_height = 720.0;
inline constexpr double ping_arrow_half_length = 26.0, ping_arrow_half_width = 20.0;
inline constexpr float ping_arrow_tail_fraction = 0.7F, ping_arrow_notch_fraction = 0.35F;
inline constexpr double ping_arrow_outline_width = 2.0, ping_arrow_font_size = 14.0, ping_arrow_hit_extent = 30.0;
inline constexpr double ping_arrow_fade_seconds = 0.2;
inline constexpr float ping_arrow_min_opacity = 0.6F;
inline constexpr float ping_arrow_behind_distance = 4.0F;

// A conservative rectangular free view. Each cut keeps the largest remaining rectangle;
// all supplied HUD rectangles are excluded, including mod-specific shell geometry.
[[nodiscard]] inline PixelRect ping_free_view(PixelRect view, const std::vector<PixelRect>& occupied) noexcept {
    for (const auto& hud : occupied) {
        const double left = std::max(view.x, hud.x), right = std::min(view.right(), hud.right());
        const double top = std::max(view.y, hud.y), bottom = std::min(view.bottom(), hud.bottom());
        if (right <= left || bottom <= top) continue;
        const std::array<PixelRect, 4> candidates{{
            {view.x, view.y, left - view.x, view.height},
            {right, view.y, view.right() - right, view.height},
            {view.x, view.y, view.width, top - view.y},
            {view.x, bottom, view.width, view.bottom() - bottom},
        }};
        view = *std::max_element(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.width * a.height < b.width * b.height;
        });
    }
    return view;
}

enum class PingEdge { left, right, top, bottom };
struct PingArrow {
    PingEdge edge{};
    std::array<double, 2> position{};
    std::array<double, 2> direction{};
    std::size_t newest{}, count{1};
};

struct PingBeaconKey {
    std::uint32_t player{};
    std::uint64_t sequence{}, placed_tick{};
    friend bool operator==(const PingBeaconKey&, const PingBeaconKey&) = default;
    friend bool operator<(const PingBeaconKey& a, const PingBeaconKey& b) noexcept {
        return std::tie(a.player, a.sequence, a.placed_tick) < std::tie(b.player, b.sequence, b.placed_tick);
    }
};
struct PingArrowFade { PingArrow arrow; double alpha{}; };
class PingArrowFades {
public:
    void retain(std::span<const PingBeaconKey> live) {
        std::erase_if(fades_, [&](const auto& entry) {
            return std::find(live.begin(), live.end(), entry.first) == live.end();
        });
    }
    [[nodiscard]] std::optional<PingArrowFade> update(PingBeaconKey key, std::optional<PingArrow> arrow, double elapsed) {
        auto found = fades_.find(key);
        if (arrow) {
            if (found == fades_.end()) found = fades_.emplace(key, PingArrowFade{*arrow, 0.0}).first;
            found->second.arrow = *arrow;
            found->second.alpha = std::min(1.0, found->second.alpha + std::max(0.0, elapsed) / ping_arrow_fade_seconds);
        } else if (found != fades_.end()) {
            found->second.alpha = std::max(0.0, found->second.alpha - std::max(0.0, elapsed) / ping_arrow_fade_seconds);
        }
        if (found == fades_.end() || found->second.alpha <= 0.0) return std::nullopt;
        return found->second;
    }
private:
    std::map<PingBeaconKey, PingArrowFade> fades_;
};

// For a point behind the near plane, preserve its screen-space direction and
// place it beyond the viewport so the normal border intersection can be used.
[[nodiscard]] inline std::array<float, 2> ping_behind_projection(float width, float height, float x, float y) noexcept {
    if (std::abs(x) + std::abs(y) < 1.0e-6F) y = 1.0F;
    const float factor = ping_arrow_behind_distance * std::max(width, height) / std::max(std::abs(x), std::abs(y));
    return {width * 0.5F + x * factor, height * 0.5F + y * factor};
}

struct PingArrowHit { PixelRect rect; float x{}, y{}; };
class PingArrowClick {
public:
    template <typename Focus>
    [[nodiscard]] bool handle(bool pressed, float x, float y, std::span<const PingArrowHit> hits, Focus&& focus) {
        if (!pressed && down_) { down_ = false; return true; }
        if (!pressed) return false;
        for (const auto& hit : hits) {
            if (x >= hit.rect.x && x <= hit.rect.right() && y >= hit.rect.y && y <= hit.rect.bottom()) {
                focus(hit.x, hit.y);
                down_ = true;
                return true;
            }
        }
        return false;
    }
private:
    bool down_{};
};

// Clip the centre-to-target ray to the inset free-view border. A visible point needs no arrow.
[[nodiscard]] inline std::optional<PingArrow> ping_arrow(const PixelRect& view, const std::array<double, 2> target,
                                                          const double scale = 1.0) noexcept {
    if (!(view.width > 0.0 && view.height > 0.0 && scale > 0.0)
        || !std::isfinite(target[0]) || !std::isfinite(target[1])) return std::nullopt;
    if (target[0] >= view.x && target[0] <= view.right() && target[1] >= view.y && target[1] <= view.bottom())
        return std::nullopt;
    const double inset = std::min({ping_arrow_inset * scale, view.width / 2.0, view.height / 2.0});
    const double cx = view.centre_x(), cy = view.centre_y();
    const double dx = target[0] - cx, dy = target[1] - cy;
    const double len = std::hypot(dx, dy);
    if (!(len > 0.0)) return std::nullopt;
    const double tx = dx == 0.0 ? std::numeric_limits<double>::infinity() : (view.width / 2.0 - inset) / std::abs(dx);
    const double ty = dy == 0.0 ? std::numeric_limits<double>::infinity() : (view.height / 2.0 - inset) / std::abs(dy);
    const double t = std::min(tx, ty);
    const PingEdge edge = tx < ty ? (dx < 0.0 ? PingEdge::left : PingEdge::right)
                                  : (dy < 0.0 ? PingEdge::top : PingEdge::bottom);
    return PingArrow{edge, {cx + dx * t, cy + dy * t}, {dx / len, dy / len}, 0, 1};
}

// Input is oldest first. Nearby arrows merge; once an edge is full, merge into its nearest group.
[[nodiscard]] inline std::vector<PingArrow> stack_ping_arrows(const std::vector<PingArrow>& arrows, double scale = 1.0) {
    std::vector<PingArrow> result;
    for (std::size_t index = 0; index < arrows.size(); ++index) {
        const auto& arrow = arrows[index];
        std::optional<std::size_t> nearest;
        double distance = std::numeric_limits<double>::infinity();
        std::size_t count{};
        for (std::size_t i = 0; i < result.size(); ++i) {
            if (result[i].edge != arrow.edge) continue;
            ++count;
            const double d = std::hypot(result[i].position[0] - arrow.position[0], result[i].position[1] - arrow.position[1]);
            if (d < distance) { distance = d; nearest = i; }
        }
        if (nearest && (distance < ping_arrow_merge_distance * scale || count >= ping_arrow_edge_limit)) {
            auto& group = result[*nearest];
            const auto group_count = group.count + 1;
            group = arrow;
            group.newest = index;
            group.count = group_count;
        } else {
            auto added = arrow;
            added.newest = index;
            result.push_back(added);
        }
    }
    return result;
}
} // namespace eawr::presentation::ui
