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
//  - cut: round trip over 2x the minimum AND goodput falling (10% under the previous interval) AND under 90% of the rate:
//    rate = 0.7 x goodput. Goodput that only follows an earlier reduction is not a cut: after a permanent rise of the round
//    trip the cuts would otherwise feed themselves down to the base rate;
//  - stall: no acknowledgement for 1.5 s with data outstanding: rate = 0.7 x goodput;
//  - the round trip runs from a chunk's departure, not from its hand-over: a transport that queues a whole window and sends it
//    at the pinned rate reports what is still queued (on_queue), otherwise the sender's own queue reads as a slow link and
//    the rate never rises (#11186);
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
    // The transport still holds the last `queued_bytes` handed over: a chunk among them has not left yet and gets the time it
    // will leave at the current rate, corrected by the next report. A chunk that has left keeps its time, also when lost data
    // is queued again. Call it before on_ack and after a batch of on_send. Without reports a chunk leaves when it is handed over.
    void on_queue(std::uint64_t queued_bytes, std::uint64_t now_ms);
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
    std::deque<std::pair<std::uint64_t, std::uint64_t>> sent_;       // end offset, departure time
    std::deque<std::pair<std::uint64_t, std::uint64_t>> rtt_min_;    // monotone queue: time, rtt (30 s window)
    std::uint64_t acked_{}, last_ack_ms_{}, interval_start_{}, interval_acked_{}, interval_rtt_sum_{}, interval_rtt_count_{};
    std::uint64_t srtt_ms_{}, intervals_{};
    std::uint64_t sent_end_{}, departed_{};   // end offsets: the last chunk handed over, everything known to have left
    double goodput_{}, prev_interval_goodput_{};
    bool started_{}, slow_start_{true}, queue_standing_{};
    PacerAction action_{PacerAction::hold};
};

// Pacing of one bulk transfer into a RUNNING match. The others' game packets share the sender's uplink, and both games are busy:
// the sender may service the transfer only every few hundred ms and pause for seconds (#11982). TransferPacer cannot be used here:
// its round trip holds those gaps. This one reads only the network's own counters (LinkStats::network) and never the game's replies.
//
//  - wait one round trip plus ACK time before measuring, including when the transfer starts;
//  - hold at 8 ms over the 30 s minimum ping. This much variation is common on TURN even with full delivery;
//  - limit: a new queue on the path (ping 12 ms over its minimum) or 40% of the rate persistently missing marks the link's measured
//    rate; the transfer goes to 80% of it (40% to empty a deep queue) and stays there for 4 s before it tries more;
//  - up: otherwise one step per reaction time of the ping (it is filtered over about 300 ms), sized to add at most about 16 ms of
//    queue in that time. A game packet then waits at most 40 ms on an uplink of 5 Mbit or more (agreed limit);
//  - a gap in the sender's own service is not a silent link, and an interval in which its queue ran dry measures nothing;
//  - stall: nothing arrives for 1.5 s of serviced time with data outstanding: half the rate.
// The transfer starts at its start rate and queues only what leaves until the next services, so a pause cannot flood a slow link.
class MatchTransferPacer {
public:
    struct Sample { std::uint64_t delivered_bytes{}, queued_bytes{}, unacked_bytes{}; std::uint32_t ping_ms{}; };
    explicit MatchTransferPacer(std::uint32_t start_rate, TransferPacerConfig config = {});
    // Call on every service of the transfer, before new data is queued: a queue that ran dry must be seen. Returns true when the rate changed.
    bool observe(const Sample& sample, std::uint64_t now_ms);
    [[nodiscard]] std::uint32_t rate() const noexcept { return rate_; }
    // Hand over chunks while the transport holds less than this.
    [[nodiscard]] std::uint64_t queue_target() const noexcept;
    [[nodiscard]] std::uint32_t goodput() const noexcept { return goodput_; }
    [[nodiscard]] std::uint32_t min_ping_ms() const noexcept { return pings_.empty() ? 0 : pings_.front().second; }
    [[nodiscard]] PacerAction last_action() const noexcept { return action_; }

private:
    bool set_rate(double value, PacerAction action);
    void measure_from(std::uint64_t delivered, std::uint64_t now_ms) { mark_bytes_ = delivered; mark_ms_ = now_ms; measuring_ = true; }

    TransferPacerConfig config_;
    std::uint32_t rate_, goodput_{};
    std::deque<std::pair<std::uint64_t, std::uint32_t>> pings_;   // monotone queue: time, ping (30 s window)
    std::uint64_t last_ms_{}, last_delivered_{}, silent_ms_{};
    double gap_ms_{33.0};                                         // smoothed time between two services
    std::uint64_t mark_ms_{}, mark_bytes_{}, wait_until_{};       // the running measurement, or when the next may start
    std::uint64_t limited_at_{}, queue_since_{};
    double limit_{};                                              // 80% of the link's measured rate, 0: none found yet
    bool started_{}, measuring_{}, queued_{};
    PacerAction action_{PacerAction::hold};
};

} // namespace eawr::net
