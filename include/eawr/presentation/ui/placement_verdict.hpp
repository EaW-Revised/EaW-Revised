#pragma once

#include "eawr/sim/math/fixed.hpp"

#include <cstdint>
#include <optional>

namespace eawr::presentation::ui {

// #10000: the reinforcement placement preview (cursor and clone tint) of a battle.
//
// Retail evaluates the placement predicate synchronously in the render frame for the hovered point (WR-13), so it never
// has a frame without an answer. The remake asks the simulation thread without waiting (a render frame never blocks on a
// tick, `LiveSession::reinforcement_point`), so a frame can have NO answer while the simulation holds the world. "No
// answer yet" is not "denied": the drawn state is the last real verdict, kept until the new point (or tick) answers, and
// the question is asked again every frame. The drawn state is false only for a real invalid answer, or while no verdict
// exists yet for the held type. A pointer with no point on the placement plane has no verdict at all (#10048): there is
// nothing to ask about, and the next point does not inherit the verdict from before.
class PlacementVerdict final {
public:
    // The drawn state: green when true, the red no-entry pointer and bad tint when false.
    [[nodiscard]] bool valid() const noexcept { return verdict_.value_or(false); }
    [[nodiscard]] const std::optional<bool>& verdict() const noexcept { return verdict_; }
    void forget() noexcept { verdict_.reset(); }
    void answered(const bool valid) noexcept { verdict_ = valid; }

private:
    std::optional<bool> verdict_;
};

// Before composing from the last cursor sample, drop a pose whose company is no longer on the pointer.
template <class Type, class ClearFn>
void discard_stale_placement(const std::optional<Type>& sampled, const std::optional<Type>& current, ClearFn&& clear) {
    if (sampled && sampled != current) clear();
}

// One render frame of the preview. The caller owns what the held unit is and where (`held_type`, `held_point`, also
// what the clone is drawn from) and the tick the last real answer was for (`checked`). `tick()` and `ask()` run only
// when a question is due: `ask()` returns the simulation's answer, or nullopt while the simulation holds the world.
// Returns true when the simulation was asked.
template <class Type, class Point, class TickFn, class AskFn>
bool placement_frame(PlacementVerdict& verdict, std::optional<std::uint64_t>& checked, std::optional<Type>& held_type,
    std::optional<Point>& held_point, const std::optional<Type>& type, const std::optional<Point>& point,
    const bool allowed, TickFn&& tick, AskFn&& ask) {
    if (held_type != type || !point) verdict.forget(); // no verdict for another type, for none, or off the plane (#10048)
    if (held_type != type || held_point != point) checked.reset(); // a moved point is asked again, its old verdict stays
    held_type = type;
    held_point = point;
    if (!type || !point || !allowed) return false;
    // WR-13: an unchanged cursor and snapshot need one predicate query, even while paused.
    const std::uint64_t now = tick();
    if (checked == now) return false;
    if (const std::optional<bool> answer = ask()) {
        verdict.answered(*answer);
        checked = now;
    }
    return true;
}

// A turned deployment facing changes the verdict too: ask again, keep what is drawn until the answer comes.
inline void placement_facing_changed(std::optional<std::uint64_t>& checked) noexcept { checked.reset(); }

// LC-42: land always uses the player's yaw. Leave the per-battle override empty for both preview and issue.
// WR-X01: only space accepts a wheel step. Input owns the gesture even when the facing stays unchanged.
[[nodiscard]] inline bool rotate_placement(const bool land, const sim::math::Fixed facing, const sim::math::Fixed step,
    std::optional<sim::math::Fixed>& deployment_facing, std::optional<std::uint64_t>& checked) noexcept {
    if (land) return false;
    constexpr auto turn = 360 * sim::math::Fixed::scale;
    auto yaw = (facing.raw() % turn + step.raw()) % turn;
    if (yaw < 0) yaw += turn;
    deployment_facing = sim::math::Fixed::from_raw(yaw);
    placement_facing_changed(checked);
    return true;
}

// The drop (WR-15): the one authoritative query. It waits for the simulation (a single event, never a per-frame wait), so
// a verdict the preview kept for a moved point can never allow or refuse a drop. The answer also becomes the drawn state.
template <class WaitFn>
[[nodiscard]] bool placement_drop(PlacementVerdict& verdict, WaitFn&& wait) {
    const bool valid = wait();
    verdict.answered(valid);
    return valid;
}

} // namespace eawr::presentation::ui
