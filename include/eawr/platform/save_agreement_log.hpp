#pragma once

#include "eawr/checkpoint/game.hpp"
#include "eawr/net/lockstep_session.hpp"
#include "eawr/platform/live_game_lockstep.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

// #8828: the one log line per agreed multiplayer save. Observer only: the numbers come from clocks read once per phase of a
// barrier, never per tick, and nothing here is read by the simulation, a hash, a save byte or the network.
namespace eawr::platform {

// The diagnostics registry for the save log: one code per line shape, documented in docs/checkpoint-format.md ("Save log").
namespace save_log {
inline constexpr std::string_view agreed = "EAWR-SAVE-0201";  // a save every voter proved and released
inline constexpr std::string_view refused = "EAWR-SAVE-0202"; // a barrier that ended without a save (the refusal reason is in the line)
inline constexpr std::string_view prebattle_skipped = "EAWR-SAVE-0203"; // a battle prompt that opened inside the autosave window (#8828 D)
} // namespace save_log

struct SaveAgreementReport {
    net::CheckpointReport barrier;
    checkpoint::GameCaptureTimings capture;
    std::uint64_t tick{};
    bool writer{};
    sim::SeatId requester{};
    std::string filename;
};

namespace save_log_detail {
// Milliseconds with one decimal (truncated), from microseconds.
inline std::string ms(const std::uint64_t micros) {
    return std::to_string(micros / 1000U) + "." + std::to_string(micros % 1000U / 100U);
}
inline std::string num(const std::uint64_t value) { return std::to_string(value); }
} // namespace save_log_detail

// "EAWR-SAVE-0201 seat=0 tick=300 ..." every phase as <name>_ms=<n.n>; the slowest peer and the per-peer arrival table last.
// `write` is null (or not done) for a peer that writes no file: the publish and disk fields then read "none".
// A file that was not written prints no times either, but `write_failed` with the reason.
inline std::string format_save_line(const SaveAgreementReport& report, const SaveWriteTimes* write = nullptr) {
    using save_log_detail::ms;
    using save_log_detail::num;
    const auto& b = report.barrier; const auto& c = report.capture;
    std::string out(b.agreed ? save_log::agreed : save_log::refused);
    const auto field = [&out](const std::string_view name, const std::string& value) {
        out += ' '; out += name; out += '='; out += value;
    };
    field("seat", num(b.self)); field("tick", num(report.tick)); field("epoch", num(b.epoch)); field("cutoff_tick", num(b.cutoff_tick));
    field("attempt", num(b.attempt)); field("leader", num(b.leader)); field("voters", num(b.voters));
    field("role", report.writer ? "writer" : "peer"); field("bytes", num(c.bytes));
    field("requester", num(report.requester.value));
    field("file", report.filename.empty() ? "none" : "\"" + report.filename + "\"");
    if (!b.agreed) field("refusal", "\"" + b.refusal + "\"");
    field("begin_to_cutoff_ms", ms(b.begin_to_cutoff_us)); field("cutoff_to_limit_ms", ms(b.cutoff_to_limit_us));
    field("capture_ms", ms(b.capture_us));
    field("recording_ms", ms(c.recording_us)); field("replay_ms", ms(c.replay_us)); field("sections_ms", ms(c.sections_us));
    field("frontier_ms", ms(c.frontier_us)); field("hash_ms", ms(c.state_hash_us)); field("scripts_ms", ms(c.scripts_us));
    field("ai_ms", ms(c.ai_us)); field("owner_ms", ms(c.owner_us)); field("resume_ms", ms(c.resume_us));
    field("other_ms", ms(c.other_us)); field("serialise_ms", ms(c.write_us));
    field("proof_wait_ms", ms(b.proof_wait_us)); field("release_wait_ms", ms(b.release_wait_us));
    field("commit_ms", ms(b.commit_us)); field("total_ms", ms(b.total_us));
    field("slowest_peer", b.has_slowest ? num(b.slowest) : "none");
    field("slowest_proof_ms", b.has_slowest ? ms(b.slowest_proof_us) : "0.0");
    field("frames_out_per_peer", num(b.frames_out_per_peer)); field("frames_in", num(b.frames_in));
    const bool settled = write && write->done.load(std::memory_order_acquire);
    if (settled && write->failure.empty()) {
        field("publish_ms", ms(write->publish_us.load(std::memory_order_relaxed)));
        field("disk_ms", ms(write->disk_us.load(std::memory_order_relaxed)));
    } else { field("publish_ms", "none"); field("disk_ms", "none"); }
    if (settled && !write->failure.empty()) {
        auto reason = write->failure;
        for (auto& c : reason) if (c == '"') c = '\''; else if (c == '\n' || c == '\r') c = ' ';
        field("write_failed", "\"" + reason + "\"");
    }
    std::string peers;
    for (std::size_t index = 0; index < b.peers.size(); ++index) {
        const auto& peer = b.peers[index];
        if (index) peers += ',';
        peers += num(peer.peer) + ":drain_ms=" + ms(peer.drain_us) + ":proof_ms=" + ms(peer.proof_us) + ":frames=" + num(peer.frames_in);
    }
    field("peers", peers);
    return out;
}

// The window rule (#8828 D): the reserved pre-battle autosave is due unless an agreed save (of any kind) COMMITTED less than
// `window` agreed ticks behind the prompt (a refused or failed barrier commits nothing). No earlier save (first prompt of a
// session, or after a load) means due; window 0 means always due. A pure function of agreed numbers: every peer asks it with the same answers, so every peer decides alike.
[[nodiscard]] inline bool prebattle_autosave_due(const std::optional<std::uint64_t> last_save_tick, const std::uint64_t tick,
    const std::uint64_t window) noexcept {
    return window == 0 || !last_save_tick || tick < *last_save_tick || tick - *last_save_tick >= window;
}

// "EAWR-SAVE-0203 tick=6300 last_save_tick=300 since_ticks=6000 window_ticks=36000": the prompt that opened at `tick` found an agreed
// save at `last_save_tick`, so no pre-battle autosave is requested for it. Every number is agreed state (never a clock).
inline std::string format_prebattle_skip_line(const std::uint64_t tick, const std::uint64_t last_save_tick, const std::uint64_t window) {
    std::string out(save_log::prebattle_skipped);
    out += " tick=" + std::to_string(tick) + " last_save_tick=" + std::to_string(last_save_tick)
        + " since_ticks=" + std::to_string(tick - last_save_tick) + " window_ticks=" + std::to_string(window);
    return out;
}

} // namespace eawr::platform
