#pragma once

#include <atomic>

namespace eawr::campaign {

// A campaign preparation running ahead of the player's Start, beside whatever the mount's current scene shows. It decodes
// into its own model store, so it never changes that scene's cache policy, and it stops between its steps once `cancelled`
// is set; what it made until then is thrown away.
struct PreparationAhead final {
    const std::atomic<bool>* cancelled{};
    [[nodiscard]] bool stopped() const noexcept { return cancelled && cancelled->load(std::memory_order_relaxed); }
};

} // namespace eawr::campaign
