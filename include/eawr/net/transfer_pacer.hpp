#pragma once

#include <cstdint>
#include <deque>
#include <utility>

namespace eawr::net {

// Adaptive pacing of one bulk transfer to one receiver (stage 2 of the slow save transfer fix). The pinned GNS provider
// seeds a link's send rate once and never adapts it, so the sender watches its own acknowledgements instead: goodput
// (acked bytes per second) and the chunk round trip. No wire change; the caller passes a millisecond clock, so the
// pacer is deterministic and has no I/O.
//
//  - starts in slow start (rate x 1.25 per control interval) and switches to additive increase (+128 KiB/s) after its
//    first back-off, like a TCP sender;
//  - increase: the link delivers at least 85% of the rate and the round trip is under 1.5x the windowed minimum;
//  - drain: round trip over 1.5x the minimum while goodput is under 90% of the rate (a queue stands): rate = 0.9 x goodput,
//    which keeps a tenth of the link free for lockstep traffic and lets the queue empty (0.5 x goodput when the round trip
//    is over 4x the minimum, so a deep queue empties before the minimum can age into it);
//  - cut: round trip over 2x the minimum AND goodput falling (10% under the previous interval): rate = 0.7 x goodput;
//  - stall: no acknowledgement for 1.5 s with data outstanding: rate = 0.7 x goodput;
//  - a round trip alone never reduces the rate (the guest's pump delay is in the sample); the rate stays between the
//    base and the configured maximum.
struct TransferPacerConfig {
    std::uint32_t base_rate = 64U * 1024U;
    std::uint32_t max_rate = 8U * 1024U * 1024U;
    std::uint32_t additive_step = 128U * 1024U;
    std::uint64_t min_window_bytes = 512U * 1024U;
    std::uint64_t max_window_bytes = 16U * 1024U * 1024U;
};

enum class PacerAction : std::uint8_t { hold, up, drain, cut, stall };

class TransferPacer {
public:
    explicit TransferPacer(std::uint32_t start_rate, TransferPacerConfig config = {});
    // A chunk that ends at `end_offset` left at `now_ms`.
    void on_send(std::uint64_t end_offset, std::uint64_t now_ms);
    // Cumulative acknowledgement. Returns true when the rate changed.
    bool on_ack(std::uint64_t acked_offset, std::uint64_t now_ms);
    // Call regularly (every few tens of ms): detects a silent link. Returns true when the rate changed.
    bool on_tick(std::uint64_t now_ms);

    [[nodiscard]] std::uint32_t rate() const noexcept { return rate_; }
    // Bytes the sender may leave unacknowledged: max(512 KiB, rate x windowed-minimum round trip x 2), capped. The minimum
    // round trip (not the smoothed one) keeps a standing queue from growing its own window, and while the last control
    // interval saw a queue (round trip over 1.5x the minimum) the window stays at its floor. The minimum is kept over a
    // 30 s window: it ages out, so a path whose round trip rises for good is followed after about 30 s, while a queue
    // that is drained hard never lives long enough to inflate it.
    [[nodiscard]] std::uint64_t window_bytes() const noexcept;
    [[nodiscard]] std::uint32_t goodput() const noexcept { return static_cast<std::uint32_t>(goodput_); }
    [[nodiscard]] std::uint64_t srtt_ms() const noexcept { return srtt_ms_; }
    [[nodiscard]] std::uint64_t min_rtt_ms() const noexcept;
    [[nodiscard]] PacerAction last_action() const noexcept { return action_; }
    [[nodiscard]] static const char* name(PacerAction action) noexcept;

private:
    bool decide(std::uint64_t now_ms);
    bool set_rate(double value, PacerAction action);

    TransferPacerConfig config_;
    std::uint32_t rate_;
    std::deque<std::pair<std::uint64_t, std::uint64_t>> sent_;       // end offset, send time
    std::deque<std::pair<std::uint64_t, std::uint64_t>> rtt_min_;    // monotone queue: time, rtt (30 s window)
    std::uint64_t acked_{}, last_ack_ms_{}, interval_start_{}, interval_acked_{}, interval_rtt_sum_{}, interval_rtt_count_{};
    std::uint64_t srtt_ms_{}, intervals_{};
    double goodput_{}, prev_interval_goodput_{};
    bool started_{}, slow_start_{true}, queue_standing_{};
    PacerAction action_{PacerAction::hold};
};

} // namespace eawr::net
