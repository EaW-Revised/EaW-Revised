#pragma once

#include <array>
#include <cstdint>

namespace eawr::net {

// The order in which a link's minimum and maximum send rate are changed so that the pair never crosses (min <= max at
// every instant, because the provider's own thread may read it between the two writes):
//   1. lower the minimum, 2. raise the maximum, 3. raise the minimum, 4. lower the maximum.
// A bound that does not change, or whose new value is 0 ("leave as it is"), is skipped.
struct SendRateStep {
    bool is_max{};            // false: the minimum, true: the maximum
    std::uint32_t value{};
};
struct SendRateSteps {
    std::array<SendRateStep, 2> step{};
    unsigned count{};
};

[[nodiscard]] constexpr SendRateSteps send_rate_steps(std::uint32_t current_min, std::uint32_t current_max,
    std::uint32_t new_min, std::uint32_t new_max) noexcept {
    SendRateSteps out;
    bool change_min = new_min != 0 && new_min != current_min;
    const bool change_max = new_max != 0 && new_max != current_max;
    // A minimum that would end above the maximum is clamped to it (the caller asks for a pair, not a crossed one).
    const std::uint32_t final_max = change_max ? new_max : current_max;
    if (change_min && new_min > final_max) new_min = final_max;
    // Lowering only the maximum below the current minimum would cross the pair: the minimum follows it down.
    if (!change_min && change_max && new_max < current_min) { new_min = new_max; change_min = true; }
    const bool lower_min = change_min && new_min < current_min;
    const bool raise_max = change_max && new_max > current_max;
    if (lower_min) out.step[out.count++] = {false, new_min};
    if (raise_max) out.step[out.count++] = {true, new_max};
    // Each bound is written at most once, so the two phases above and the two below never exceed two writes together.
    if (change_min && !lower_min && out.count < 2) out.step[out.count++] = {false, new_min};
    if (change_max && !raise_max && out.count < 2) out.step[out.count++] = {true, new_max};
    return out;
}

} // namespace eawr::net
