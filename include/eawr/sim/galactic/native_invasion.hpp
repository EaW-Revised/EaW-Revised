#pragma once

#include "eawr/sim/galactic/types.hpp"

namespace eawr::sim::galactic {
// WGA-233/236: retained data for explicit native invasion admission and return.
struct NativeInvasion {
    enum class State : std::uint8_t { unqueued, pending, conflict, completed } state{State::pending};
    std::uint64_t request{};
    PlayerId invader{}, defender{};
    FleetId fleet{};
    PlanetId planet{};
    std::vector<FleetMember> transports; // direct fleet contents, in original order
    EntityId conflict{};
    bool success{}, reader_released{};
    // WGS-P10: who gave the order, whether or not a plan still reads the result (reader_released). An AI's waiting order ends when a human
    // takes the faction. `other`: a person, a story script, and a released order of a save from before the origin was kept.
    enum class Origin : std::uint8_t { other, ai_plan, ai_raid } origin{Origin::other};
    // A human took the faction from the AI while the order was a battle: the battle goes on, but it is not arbitrated a second time.
    bool taken{};
    bool operator==(const NativeInvasion&) const = default;
};
// Reader and origin share one saved and hashed byte, so the bytes change only for a released order of an AI. 0: a plan of the AI reads it
// (nobody else holds a request between two commands); released: 1 other, 2 a plan of the AI, 3 a raid of the AI. 4 more: `taken`.
[[nodiscard]] constexpr std::uint8_t invasion_origin_byte(const NativeInvasion& row) noexcept {
    return static_cast<std::uint8_t>((row.reader_released ? 1U + static_cast<unsigned>(row.origin) : 0U) + (row.taken ? 4U : 0U));
}
// False for a byte invasion_origin_byte() never gives.
[[nodiscard]] constexpr bool set_invasion_origin(NativeInvasion& row, const std::uint8_t byte) noexcept {
    if (byte > 7U || byte == 5U) return false;
    row.taken = byte >= 4U; row.reader_released = (byte & 3U) != 0U;
    row.origin = row.reader_released ? static_cast<NativeInvasion::Origin>((byte & 3U) - 1U) : NativeInvasion::Origin::ai_plan;
    return true;
}
} // namespace eawr::sim::galactic
