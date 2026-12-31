#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/seat.hpp"

#include <cstdint>
#include <cstddef>
#include <chrono>
#include <optional>
#include <span>
#include <vector>

namespace eawr::net {

using PeerIndex = std::uint32_t;
inline constexpr std::size_t max_match_seats = sim::max_match_seats;
inline constexpr std::size_t max_match_human_sides = sim::max_match_human_sides;
enum class LinkState : std::uint8_t { connecting, open, closed };
struct Received {
    PeerIndex from{};
    std::vector<std::uint8_t> frame;
    // Local receipt of the native message that made this ordered frame ready.
    // Diagnostics only: never encoded, hashed or used for admission.
    std::optional<std::chrono::steady_clock::time_point> received_at{};
};

// Local transport observations only; never part of sealed input or simulation state.
// Jitter is the smoothed absolute difference between consecutive RTT samples.
struct LinkStats {
    std::chrono::microseconds last_rtt{}, smoothed_rtt{}, jitter{};
    std::uint64_t sample_count{};
    // Share of recent packets lost on this link, percent; 0 when the transport cannot tell (#4043).
    double loss_pct{};
    // Bytes accepted by send that have not left this machine yet (including data queued again after a loss), read at the
    // call, not at the sampling cadence above. Empty when the transport cannot tell.
    std::optional<std::uint64_t> queued_bytes{};
    // The network's own view of the link, read at the call and independent of how often either game services it: all reliable
    // bytes the other machine has acknowledged so far (compare two readings), those on the way, and the current round trip
    // without the acknowledgement's own delay. Empty when the transport cannot tell.
    struct Network { std::uint64_t delivered_bytes{}, unacked_bytes{}; std::uint32_t ping_ms{}; };
    std::optional<Network> network{};
    // The transport identified a direct, probably local path. A short ping alone cannot establish this.
    bool fast_local{};
};

// What a send-rate floor request found and did on one link (transfer start re-seed).
struct SendRateReport {
    std::uint32_t before{}, after{};   // bytes per second the transport paces this link at
    std::int32_t ping_ms{-1};          // -1 when unknown
    bool controlled{};                 // false when the transport has no send-rate control
};

// One reliable, ordered stream per remote peer; the transport frames whole messages.
class MessageTransport {
public:
    virtual ~MessageTransport() = default;
    virtual core::Result<void> send(PeerIndex to, std::span<const std::uint8_t> frame) = 0;
    virtual std::optional<Received> poll() = 0;
    // For a helper thread while the I/O owner is blocked outside this transport and has handed it over (a long simulation
    // step, #10791): send `frame` and move queued I/O now, delivering nothing. A transport whose send already transmits
    // needs no override.
    virtual core::Result<void> send_busy(PeerIndex to, std::span<const std::uint8_t> frame) { return send(to, frame); }
    virtual LinkState link(PeerIndex peer) const = 0;
    virtual PeerIndex self() const = 0;
    virtual std::uint32_t peer_count() const = 0;
    // Query on the same I/O owner's thread as poll/link. Unknown until measured,
    // and for adapters without a measurement facility. Consumers can detect
    // stale observations when sample_count stops advancing.
    virtual std::optional<LinkStats> link_stats(PeerIndex) const { return std::nullopt; }
    // Sets the link's minimum send rate (bytes per second) and reports the rate before and after. A WAN link seeds its
    // rate from one early RTT sample and has no adaptive growth afterwards, so a bulk transfer lifts the floor for its
    // own duration and puts the base floor back when it ends. Call on the thread that owns send/poll for this transport.
    // Adapters without rate control report {}.
    virtual SendRateReport set_send_rate_floor(PeerIndex, std::uint32_t) { return {}; }
    // Sets the link's minimum AND maximum send rate (a pacer can then also lower the rate). 0 leaves a bound as it is.
    virtual SendRateReport set_send_rate_limits(PeerIndex, std::uint32_t /*min_bps*/, std::uint32_t /*max_bps*/) { return {}; }
    // Already decoded application frames awaiting this consumer, not native packet ACKs.
    virtual std::size_t queued_received(PeerIndex) const { return 0; }
    // Changes only when a replacement authenticated stream is published. Zero
    // means the adapter has no stream-generation observation.
    virtual std::uint64_t edge_identity(PeerIndex) const { return 0; }
    // Close a stream that violated the session protocol or cannot recover its
    // bounded input tail. A room mesh must expose final pair-failure evidence.
    virtual void fail_repair(PeerIndex, unsigned) {}
};

} // namespace eawr::net
