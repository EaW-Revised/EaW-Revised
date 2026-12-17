#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

// A battle script's Scroll_Camera_To outside a story cinematic (docs/behaviour/object-presentation-calls.md, OPC-20): the look-at
// point goes toward the target by a fixed step on each camera service (each rendered frame) and snaps onto it once it is within
// one step. The player's input does not stop it: each step starts from where the camera stands. Presentation only; it owns no
// engine type. Coordinates are source X and Y on the battle plane.
namespace eawr::presentation::camera {

inline constexpr double script_scroll_step = 10.0;

// Where the camera's look-at can stand (the live camera bounds); unbounded unless given.
struct ScriptScrollBounds final {
    std::array<double, 2> lowest{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
    std::array<double, 2> highest{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
};

class ScriptScroll final {
public:
    using Bounds = ScriptScrollBounds;
    struct Step final {
        std::array<double, 2> look_at{};
        bool arrived{};
        std::optional<std::uint64_t> follow; // on arrival only: the object the camera follows from here
    };
    [[nodiscard]] bool active() const noexcept { return target_.has_value(); }
    [[nodiscard]] std::optional<std::uint64_t> object() const noexcept { return object_; }
    // A new call replaces the one under way.
    void start(const std::array<double, 2>& target, const std::optional<std::uint64_t> object) noexcept {
        target_ = target;
        object_ = object;
    }
    void stop() noexcept {
        target_.reset();
        object_.reset();
    }
    // One camera service from `from`. `object_at` is where the object to follow stands now (empty: it has none, or it is gone);
    // the target moves with it. A target outside `bounds` is one the camera cannot reach: the scroll goes to the nearest point
    // inside them and arrives there.
    [[nodiscard]] std::optional<Step> step(const std::array<double, 2>& from, const std::optional<std::array<double, 2>>& object_at,
        const Bounds& bounds = {}) noexcept {
        if (!target_) return std::nullopt;
        if (object_at) target_ = *object_at;
        const std::array<double, 2> aim{std::clamp((*target_)[0], bounds.lowest[0], bounds.highest[0]),
            std::clamp((*target_)[1], bounds.lowest[1], bounds.highest[1])};
        const double x = aim[0] - from[0], y = aim[1] - from[1];
        const double distance = std::sqrt(x * x + y * y);
        if (distance >= script_scroll_step) {
            const double share = script_scroll_step / distance;
            return Step{{from[0] + x * share, from[1] + y * share}, false, std::nullopt};
        }
        Step last{aim, true, object_at ? object_ : std::nullopt};
        stop();
        return last;
    }

private:
    std::optional<std::array<double, 2>> target_;
    std::optional<std::uint64_t> object_;
};

} // namespace eawr::presentation::camera
