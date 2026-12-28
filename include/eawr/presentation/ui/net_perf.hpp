#pragma once

// #4043: the network half of the performance overlay (docs/ui/perf-overlay.md). Per-peer link
// quality, the ledger of ticks the simulation spent waiting for a remote seat's inputs, and a
// one-line verdict that tells the owner whether an online match chugs because of the game or
// because of the network. Presentation state read from wall-clock timers and local transport
// observations; it never enters a command, a snapshot, the replay, lockstep or a hash.

#include <cstddef>
#include <cstdint>
#include <array>
#include <deque>
#include <string>
#include <vector>

namespace eawr::presentation::ui {

// The ledger keeps this much history for "longest wait".
inline constexpr std::uint64_t net_perf_history_ms = 10000;
// A driver that polls faster than the clock ticks must not grow or rescan the ledger without bound.
inline constexpr std::size_t net_perf_max_episodes = 512;
// The per-second figures cover this window.
inline constexpr std::uint64_t net_perf_second_ms = 1000;
// More waiting than this in the last second (or a wait this long right now) blames the network.
inline constexpr std::uint64_t net_perf_blame_ms = 100;
// A frame or tick slower than this (one 30 Hz tick plus half a millisecond) blames the game.
inline constexpr double net_perf_game_ms = 1000.0 / 30.0 + 0.5;
// legacy #7528: a wait is the peer's own pace, not the link, when its inputs advance at least this many times slower than
// the match speed, our tick cost and the link can explain, over a link with no more jitter and loss than this.
inline constexpr double net_perf_peer_slow_factor = 2.0;
inline constexpr double net_perf_steady_jitter_ms = 20.0;
inline constexpr double net_perf_steady_loss_pct = 1.0;
// The godot.log summary line repeats this often while a match runs.
inline constexpr double net_perf_log_seconds = 5.0;

// How a peer's link is carried, read from the transport. relay is a relayed link whose provider is not known (yet);
// relay_own and relay_cloudflare name the TURN provider. unknown until the link is open or when the transport cannot
// tell (a plain LAN stream).
enum class NetRoute { unknown, direct, relay, relay_own, relay_cloudflare };
// The stable token for logs and reports ("direct", "relay-own", ...) and the words for the overlay ("relay (own)").
[[nodiscard]] const char* net_route_name(NetRoute route);
[[nodiscard]] const char* net_route_text(NetRoute route);

struct NetPeerLink final {
    std::uint32_t peer{};
    bool measured{};        // false until the transport has a round-trip sample
    double rtt_ms{};
    double jitter_ms{};
    double loss_pct{};      // packets lost in the recent window, 0 when the transport cannot tell
    NetRoute route{NetRoute::unknown};
    bool route_lossy{};     // a relayed link whose receive loss stayed high for a while (transport observation only)
    double input_tick_ms{}; // observed sealed-input cadence; zero until measured, never remote CPU time
    std::uint64_t receipt_samples{};
    double receipt_avg_ms{}, receipt_max_ms{};
};

// What the transport says about one peer's route: how it is carried and whether it has been lossy for a while.
struct NetRouteInfo final {
    NetRoute route{NetRoute::unknown};
    bool lossy{};
};

// What the ledger knows at one instant.
enum class NetWaitKind : std::uint8_t { batch, queued, hash, timing, other };
struct NetStallSnapshot final {
    std::array<std::uint32_t, 5> stalls_by_kind{};
    std::array<std::uint64_t, 5> ms_by_kind{};
    bool waiting{};
    std::uint32_t wait_peer{};           // the first seat the simulation waits for (valid while waiting)
    std::uint64_t wait_ms{};             // how long this wait has lasted so far
    std::uint32_t stalls_last_second{};  // waits that were running at any point in the last second
    std::uint64_t stalled_ms_last_second{};
    std::uint64_t longest_ms_last_second{};
    std::uint32_t longest_peer_last_second{};
    std::uint64_t longest_ms_10s{};      // the longest wait in the last 10 s, the running one included
    std::uint32_t longest_peer_10s{};
};

// Counts every wait, however short: the stall-start log line only fires after a second.
class NetStallLedger final {
public:
    // Called once per driver poll with the monotonic clock in milliseconds. `peer` is the seat
    // the simulation waits for first and is ignored while `waiting` is false.
    void observe(std::uint64_t now_ms, bool waiting, std::uint32_t peer, NetWaitKind kind = NetWaitKind::batch);
    [[nodiscard]] NetStallSnapshot snapshot(std::uint64_t now_ms) const;
    void reset();

private:
    struct Episode final {
        std::uint64_t start{};
        std::uint64_t end{};
        std::uint32_t peer{};
        NetWaitKind kind{NetWaitKind::batch};
    };
    void trim(std::uint64_t now_ms);
    std::deque<Episode> episodes_;
    std::deque<Episode> classified_;
    bool waiting_{};
    std::uint64_t since_{};
    std::uint32_t peer_{};
    NetWaitKind kind_{NetWaitKind::batch};
    std::uint64_t class_since_{};
};

struct NetPerfReport final {
    std::uint32_t seat{};
    std::vector<NetPeerLink> peers;
    NetStallSnapshot stall;
    double frame_ms{};  // the overlay's frame time (window average)
    double sim_ms{};    // the simulation's cost per tick (window average)
    std::uint64_t input_delay_ticks{}, lead_ticks{};
    double local_tick_ms{}; // observed completed-tick cadence, stalls included
    double max_poll_gap_ms{};
    double tick_ms{1000.0 / 30.0}; // one tick at the agreed match speed: 33.3 ms at 1x, 16.7 ms at 2x
};
// The sealed input delay as wall-clock time at the agreed match speed.
[[nodiscard]] inline double net_input_delay_ms(const NetPerfReport& report) {
    return static_cast<double>(report.input_delay_ticks) * report.tick_ms;
}

// peer: the waited-for player's PC runs the match too slowly while its link is fine.
enum class NetBlame { ok, network, peer, game };

struct NetVerdict final {
    NetBlame blame{NetBlame::ok};
    std::string text;  // "network: waiting on peer 1 640 ms", "peer slow: peer 1 at 300 ms per tick",
                       // "game: frame 48 ms, sim 31 ms" or "ok"
};

[[nodiscard]] NetVerdict net_verdict(const NetPerfReport& report);
// The player hint for a degraded route, "Network route degraded (relay own, 22% loss)" for the lossiest flagged peer; empty
// when no link is flagged. Observation only: nothing switches the route.
[[nodiscard]] std::string net_route_hint(const NetPerfReport& report);
// One stable line for godot.log: "EAWR net summary seat=0 verdict=ok wait_peer=- ...".
[[nodiscard]] std::string net_summary_line(const NetPerfReport& report);
// The `net_perf` object of the end-of-match report.
[[nodiscard]] std::string net_report_json(const NetPerfReport& report);

} // namespace eawr::presentation::ui
