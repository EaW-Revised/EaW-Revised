#include "eawr/presentation/ui/net_perf.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace eawr::presentation::ui {

namespace {

[[nodiscard]] std::string fixed(const char* pattern, const double value) {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), pattern, value);
    return buffer;
}

[[nodiscard]] const char* blame_name(const NetBlame blame) {
    switch (blame) {
    case NetBlame::network: return "network";
    case NetBlame::peer: return "peer-slow";
    case NetBlame::game: return "game";
    case NetBlame::ok: break;
    }
    return "ok";
}

// The waited-for peer when its own pace explains the wait, else null. Its input cadence includes every lockstep stall, so
// what the match speed, our own tick cost or the link's one-way time over the input delay can cause is ruled out first.
// A stopped peer has no cadence (0) and stays a network wait.
[[nodiscard]] const NetPeerLink* slow_peer(const NetPerfReport& report, const std::uint32_t peer) {
    const auto link = std::find_if(report.peers.begin(), report.peers.end(), [&](const NetPeerLink& row) { return row.peer == peer; });
    if (link == report.peers.end() || !link->measured || link->input_tick_ms <= 0.0) return nullptr;
    if (link->route_lossy || link->loss_pct > net_perf_steady_loss_pct || link->jitter_ms > net_perf_steady_jitter_ms) return nullptr;
    // Our own receive backlog, a hash exchange or a timing vote is not a missing input.
    const std::uint64_t missing_ms = report.stall.ms_by_kind[static_cast<std::size_t>(NetWaitKind::batch)];
    if (missing_ms * 2 < report.stall.stalled_ms_last_second) return nullptr;
    const double link_tick_ms = (link->rtt_ms / 2.0 + link->jitter_ms)
        / static_cast<double>(std::max<std::uint64_t>(report.input_delay_ticks, 1));
    const double explained_ms = std::max({report.tick_ms, report.sim_ms, link_tick_ms});
    return link->input_tick_ms >= explained_ms * net_perf_peer_slow_factor ? &*link : nullptr;
}

} // namespace

const char* net_route_name(const NetRoute route) {
    switch (route) {
    case NetRoute::direct: return "direct";
    case NetRoute::relay: return "relay";
    case NetRoute::relay_own: return "relay-own";
    case NetRoute::relay_cloudflare: return "relay-cloudflare";
    case NetRoute::unknown: break;
    }
    return "unknown";
}

const char* net_route_text(const NetRoute route) {
    switch (route) {
    case NetRoute::direct: return "direct";
    case NetRoute::relay: return "relay";
    case NetRoute::relay_own: return "relay (own)";
    case NetRoute::relay_cloudflare: return "relay (cloudflare)";
    case NetRoute::unknown: break;
    }
    return "unknown";
}

void NetStallLedger::observe(const std::uint64_t now_ms, const bool waiting, const std::uint32_t peer, NetWaitKind kind) {
    if (waiting_ && (!waiting || kind != kind_)) {
        classified_.push_back({class_since_, now_ms, peer_, kind_});
        if (classified_.size() > net_perf_max_episodes) classified_.pop_front();
        class_since_ = now_ms;
        kind_ = kind;
    }
    if (waiting && !waiting_) {
        waiting_ = true;
        since_ = now_ms;
        peer_ = peer;
        kind_ = kind;
        class_since_ = now_ms;
    } else if (!waiting && waiting_) {
        waiting_ = false;
        episodes_.push_back({since_, now_ms, peer_});
        if (episodes_.size() > net_perf_max_episodes) episodes_.pop_front();
    }
    trim(now_ms);
}

void NetStallLedger::trim(const std::uint64_t now_ms) {
    while (!episodes_.empty() && now_ms > episodes_.front().end && now_ms - episodes_.front().end > net_perf_history_ms)
        episodes_.pop_front();
    while (!classified_.empty() && now_ms > classified_.front().end && now_ms - classified_.front().end > net_perf_history_ms)
        classified_.pop_front();
}

void NetStallLedger::reset() {
    episodes_.clear();
    classified_.clear();
    waiting_ = false;
}

NetStallSnapshot NetStallLedger::snapshot(const std::uint64_t now_ms) const {
    NetStallSnapshot out;
    const std::uint64_t second_from = now_ms > net_perf_second_ms ? now_ms - net_perf_second_ms : 0;
    const std::uint64_t history_from = now_ms > net_perf_history_ms ? now_ms - net_perf_history_ms : 0;
    const auto add = [&](const Episode& episode) {
        if (episode.end < history_from) return;
        const std::uint64_t length = episode.end - episode.start;
        if (length > 0 && length >= out.longest_ms_10s) { out.longest_ms_10s = length; out.longest_peer_10s = episode.peer; }
        if (episode.end < second_from) return;
        ++out.stalls_last_second;
        out.stalled_ms_last_second += episode.end - std::max(episode.start, second_from);
        if (length >= out.longest_ms_last_second) { out.longest_ms_last_second = length; out.longest_peer_last_second = episode.peer; }
    };
    for (const Episode& episode : episodes_) add(episode);
    const auto classify = [&](const Episode& episode) {
        if (episode.end < second_from) return;
        const auto index = static_cast<std::size_t>(episode.kind);
        ++out.stalls_by_kind[index];
        out.ms_by_kind[index] += episode.end - std::max(episode.start, second_from);
    };
    for (const auto& episode : classified_) classify(episode);
    if (waiting_) {
        out.waiting = true;
        out.wait_peer = peer_;
        out.wait_ms = now_ms > since_ ? now_ms - since_ : 0;
        add({since_, std::max(now_ms, since_), peer_, kind_});
        classify({class_since_, std::max(now_ms, class_since_), peer_, kind_});
    }
    return out;
}

std::string net_route_hint(const NetPerfReport& report) {
    const NetPeerLink* worst = nullptr;
    for (const NetPeerLink& peer : report.peers)
        if (peer.route_lossy && (worst == nullptr || peer.loss_pct > worst->loss_pct)) worst = &peer;
    if (worst == nullptr) return {};
    const char* carried = "relay";
    if (worst->route == NetRoute::relay_own) carried = "relay own";
    else if (worst->route == NetRoute::relay_cloudflare) carried = "relay cloudflare";
    return std::string("Network route degraded (") + carried + ", " + fixed("%.0f", worst->loss_pct) + "% loss)";
}

NetVerdict net_verdict(const NetPerfReport& report) {
    const NetStallSnapshot& stall = report.stall;
    NetVerdict out;
    if ((stall.waiting && stall.wait_ms >= net_perf_blame_ms) || stall.stalled_ms_last_second >= net_perf_blame_ms) {
        const bool running = stall.waiting && stall.wait_ms >= stall.longest_ms_last_second;
        const std::uint32_t peer = running ? stall.wait_peer : stall.longest_peer_last_second;
        const std::uint64_t ms = running ? stall.wait_ms : stall.longest_ms_last_second;
        if (const NetPeerLink* slow = slow_peer(report, peer)) {
            out.blame = NetBlame::peer;
            out.text = "peer slow: peer " + std::to_string(peer) + " at " + fixed("%.0f", slow->input_tick_ms) + " ms per tick";
        } else {
            out.blame = NetBlame::network;
            out.text = "network: waiting on peer " + std::to_string(peer) + " " + std::to_string(ms) + " ms";
        }
    } else if (report.frame_ms > net_perf_game_ms || report.sim_ms > net_perf_game_ms) {
        out.blame = NetBlame::game;
        out.text = "game: frame " + fixed("%.0f", report.frame_ms) + " ms, sim " + fixed("%.0f", report.sim_ms) + " ms";
    } else {
        out.text = "ok";
    }
    return out;
}

std::string net_summary_line(const NetPerfReport& report) {
    const NetStallSnapshot& stall = report.stall;
    std::ostringstream out;
    out << "EAWR net summary seat=" << report.seat << " verdict=" << blame_name(net_verdict(report).blame) << " wait_peer=";
    if (stall.waiting) out << stall.wait_peer;
    else out << '-';
    out << " wait_ms=" << (stall.waiting ? stall.wait_ms : 0) << " stalls_per_s=" << stall.stalls_last_second
        << " stalled_ms_1s=" << stall.stalled_ms_last_second << " longest_ms_10s=" << stall.longest_ms_10s
        << " frame_ms=" << fixed("%.1f", report.frame_ms) << " sim_ms=" << fixed("%.1f", report.sim_ms);
    if (report.input_delay_ticks) out << " lead_ticks=" << report.lead_ticks << " input_delay_ms="
        << fixed("%.1f", net_input_delay_ms(report))
        << " local_tick_ms=" << fixed("%.1f", report.local_tick_ms);
    constexpr std::array names{"batch", "queued", "hash", "timing", "other"};
    for (std::size_t index = 0; index < names.size(); ++index)
        out << " wait_" << names[index] << "_s=" << stall.stalls_by_kind[index] << " wait_" << names[index] << "_ms=" << stall.ms_by_kind[index];
    out << " poll_gap_max_ms=" << fixed("%.1f", report.max_poll_gap_ms);
    out << " peers=";
    if (report.peers.empty()) out << '-';
    for (std::size_t index = 0; index < report.peers.size(); ++index) {
        const NetPeerLink& peer = report.peers[index];
        out << (index == 0 ? "" : ";") << peer.peer << ":route=" << net_route_name(peer.route) << (peer.route_lossy ? ",degraded" : "") << ',';
        if (!peer.measured) out << "unmeasured";
        else out << "rtt_ms=" << fixed("%.0f", peer.rtt_ms) << ",jitter_ms=" << fixed("%.0f", peer.jitter_ms)
                 << ",loss_pct=" << fixed("%.1f", peer.loss_pct);
        if (peer.input_tick_ms > 0.0) out << ",input_tick_ms=" << fixed("%.1f", peer.input_tick_ms);
        if (peer.receipt_samples) out << ",receive_consume_avg_ms=" << fixed("%.1f", peer.receipt_avg_ms)
            << ",receive_consume_max_ms=" << fixed("%.1f", peer.receipt_max_ms);
    }
    return out.str();
}

std::string net_report_json(const NetPerfReport& report) {
    const NetStallSnapshot& stall = report.stall;
    const NetVerdict verdict = net_verdict(report);
    std::ostringstream out;
    out << "{\"seat\": " << report.seat << ", \"verdict\": \"" << blame_name(verdict.blame) << "\", \"verdict_text\": \""
        << verdict.text << "\", \"waiting\": " << (stall.waiting ? "true" : "false") << ", \"wait_peer\": ";
    if (stall.waiting) out << stall.wait_peer;
    else out << "null";
    out << ", \"wait_ms\": " << (stall.waiting ? stall.wait_ms : 0) << ", \"stalls_per_s\": " << stall.stalls_last_second
        << ", \"stalled_ms_1s\": " << stall.stalled_ms_last_second << ", \"longest_ms_10s\": " << stall.longest_ms_10s
        << ", \"longest_peer_10s\": " << stall.longest_peer_10s << ", \"frame_ms\": " << fixed("%.3f", report.frame_ms)
        << ", \"sim_ms\": " << fixed("%.3f", report.sim_ms)
        << ", \"lead_ticks\": " << report.lead_ticks << ", \"input_delay_ticks\": " << report.input_delay_ticks
        << ", \"input_delay_ms\": " << fixed("%.3f", net_input_delay_ms(report))
        << ", \"local_tick_ms\": " << fixed("%.3f", report.local_tick_ms)
        << ", \"poll_gap_max_ms\": " << fixed("%.3f", report.max_poll_gap_ms) << ", \"wait_classes\": [";
    for (std::size_t index = 0; index < stall.stalls_by_kind.size(); ++index)
        out << (index ? ", " : "") << "{\"stalls_per_s\": " << stall.stalls_by_kind[index] << ", \"ms\": " << stall.ms_by_kind[index] << "}";
    out << "], \"peers\": [";
    for (std::size_t index = 0; index < report.peers.size(); ++index) {
        const NetPeerLink& peer = report.peers[index];
        out << (index == 0 ? "" : ", ") << "{\"peer\": " << peer.peer << ", \"route\": \"" << net_route_name(peer.route) << "\", \"route_lossy\": " << (peer.route_lossy ? "true" : "false") << ", \"measured\": " << (peer.measured ? "true" : "false")
            << ", \"rtt_ms\": " << fixed("%.1f", peer.rtt_ms) << ", \"jitter_ms\": " << fixed("%.1f", peer.jitter_ms)
            << ", \"loss_pct\": " << fixed("%.1f", peer.loss_pct)
            << ", \"input_tick_ms\": " << fixed("%.3f", peer.input_tick_ms)
            << ", \"receipt_samples\": " << peer.receipt_samples
            << ", \"receive_consume_avg_ms\": " << fixed("%.3f", peer.receipt_avg_ms)
            << ", \"receive_consume_max_ms\": " << fixed("%.3f", peer.receipt_max_ms) << "}";
    }
    out << "]}";
    return out.str();
}

} // namespace eawr::presentation::ui
