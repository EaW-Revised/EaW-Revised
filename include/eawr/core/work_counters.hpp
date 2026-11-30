#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace eawr::core::work {

// Observer-only call counters for the expensive, repeatable pieces of the agreed-save path (#8828). They are bumped once per
// call (a relaxed increment, no clock), read only by tests and the save log line, and never enter state, a hash, a save
// byte or the network. A contract test counts them per agreed save to keep the work to one capture, one hash, one write.
enum class Kind : std::size_t {
    game_capture,       // checkpoint capture(): the recording, the sections and the full state hash
    state_hash,         // GameSession::state_sha256(): the full recompute including script and AI state
    history_frontier,   // recording copy + replay serialise + chained sha256 for a history boundary
    checkpoint_write,   // write_checkpoint(): the container serialise
    checkpoint_parse,   // parse_checkpoint(): the container parse
    capture_commitment, // the sha256 over every section
    count_
};

inline std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Kind::count_)>& counters() noexcept {
    static std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Kind::count_)> value{};
    return value;
}
inline void bump(const Kind kind) noexcept { counters()[static_cast<std::size_t>(kind)].fetch_add(1, std::memory_order_relaxed); }
[[nodiscard]] inline std::uint64_t read(const Kind kind) noexcept {
    return counters()[static_cast<std::size_t>(kind)].load(std::memory_order_relaxed);
}
// The calls since `before` was taken.
struct Snapshot {
    std::array<std::uint64_t, static_cast<std::size_t>(Kind::count_)> value{};
    [[nodiscard]] static Snapshot take() noexcept {
        Snapshot out;
        for (std::size_t index = 0; index < out.value.size(); ++index) out.value[index] = read(static_cast<Kind>(index));
        return out;
    }
    [[nodiscard]] std::uint64_t since(const Snapshot& before, const Kind kind) const noexcept {
        const auto index = static_cast<std::size_t>(kind);
        return value[index] - before.value[index];
    }
};

} // namespace eawr::core::work
