#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace eawr::net {

// Digests of one sender's accepted sealed batches, by tick, so a batch that arrives twice (a repaired link repeats its tail)
// can be told from one that contradicts what this peer already accepted. Only the newest rows are kept: a sender repeats at
// most the input horizon it retains behind its own completed tick, so a session of any length holds a bounded number.
// A tick without a row has no digest, and the session refuses its batch as it refuses any unverified old one.
class BatchDigests final {
public:
    using Digest = std::array<std::uint8_t, 32>;
    static constexpr std::size_t minimum_window = 4096;

    // Forgets everything: rows for [first, end) follow through set().
    void restart(const std::uint64_t first, const std::uint64_t end) {
        first_ = std::min(first, end);
        rows_.assign(static_cast<std::size_t>(end > first ? end - first : 0), Digest{});
    }
    void set(const std::uint64_t tick, const Digest& digest) {
        if (holds(tick)) rows_[static_cast<std::size_t>(tick - first_)] = digest;
    }
    // The next tick in order. `horizon` is the session's current input horizon; the window never shrinks with it, because a
    // sender may still hold the longer tail.
    void push(const Digest& digest, const std::uint64_t horizon) {
        window_ = std::max(window_, static_cast<std::size_t>(4 * horizon));
        rows_.push_back(digest);
        while (rows_.size() > window_) { rows_.pop_front(); ++first_; }
    }
    [[nodiscard]] bool matches(const std::uint64_t tick, const Digest& digest) const noexcept {
        return holds(tick) && rows_[static_cast<std::size_t>(tick - first_)] == digest;
    }
    [[nodiscard]] bool holds(const std::uint64_t tick) const noexcept { return tick >= first_ && tick - first_ < rows_.size(); }
    [[nodiscard]] std::size_t size() const noexcept { return rows_.size(); }

private:
    std::deque<Digest> rows_;
    std::uint64_t first_{};
    std::size_t window_{minimum_window};
};

} // namespace eawr::net
