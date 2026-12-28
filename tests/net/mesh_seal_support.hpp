#pragma once

#include "eawr/net/mesh_incident.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace eawr::testing {

// The pair keys and the match of a test room, and what one seat can seal or check with its own keys.
inline std::array<std::uint8_t, 32> pair_key(net::PeerIndex a, net::PeerIndex b) {
    std::array<std::uint8_t, 32> key{};
    key.fill(static_cast<std::uint8_t>(16 * std::min(a, b) + std::max(a, b) + 1));
    return key;
}
inline std::array<std::uint8_t, 32> match_of(std::uint8_t value = 7) {
    std::array<std::uint8_t, 32> match{};
    match.fill(value);
    return match;
}
inline decltype(net::MeshIncidentOptions::seal) seal_of(net::PeerIndex self) {
    return [self](net::PeerIndex by, net::PeerIndex to, std::uint64_t incident, std::span<const std::uint8_t> statement)
        -> std::optional<net::MeshSeal> {
        if ((self != by && self != to) || by == to) return std::nullopt;
        return net::mesh_seal(pair_key(by, to), match_of(), by, to, incident, statement);
    };
}

} // namespace eawr::testing
