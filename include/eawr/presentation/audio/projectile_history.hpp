#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace eawr::presentation::audio {

// One fire cue per projectile, even across snapshots. Volley IDs tend to be consecutive.
// Keep the exact union of *seen* IDs as disjoint inclusive ranges: a missed snapshot or
// a payload that never appeared can leave a hole, and the next tick may fill that hole.
class ProjectileHistory final {
    struct Range final {
        std::uint64_t first;
        std::uint64_t last;
    };
    std::vector<Range> seen_;

    [[nodiscard]] auto at_or_after(const std::uint64_t id) {
        return std::lower_bound(seen_.begin(), seen_.end(), id,
            [](const Range& range, const std::uint64_t key) { return range.last < key; });
    }

public:
    [[nodiscard]] bool first_seen(const std::uint64_t id) {
        const auto right = at_or_after(id);
        if (right != seen_.end() && right->first <= id) return false;

        // Both differences are positive here, including when a range touches 0 or UINT64_MAX.
        const bool joins_right = right != seen_.end() && right->first - id == 1;
        if (right != seen_.begin() && id - (right - 1)->last == 1) {
            (right - 1)->last = joins_right ? right->last : id;
            if (joins_right) seen_.erase(right);
        } else if (joins_right) {
            right->first = id;
        } else {
            seen_.insert(right, Range{id, id});
        }
        return true;
    }

    // Only retire IDs below the oldest in flight, as in the original set. In particular,
    // a hole inside the current volley is not evidence that the earlier shots have landed.
    void retire_before(const std::uint64_t oldest) {
        seen_.erase(seen_.begin(), at_or_after(oldest));
        if (!seen_.empty()) seen_.front().first = std::max(seen_.front().first, oldest);
    }
};

} // namespace eawr::presentation::audio
