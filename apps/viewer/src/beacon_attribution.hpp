#pragma once

#include "eawr/net/match_ping.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/tactical/types.hpp"

namespace eawr::viewer {

// #9382: whether a sender's message belongs to this beacon: the same player and the same spot. The message carries the picked
// point the order was made from, so its conversion gives the beacon's own x and y. The order sequence cannot tell: the sender
// counts its own orders, a campaign battle numbers them differently.
[[nodiscard]] inline bool beacon_message_matches(const net::MatchPingReceived& entry, const sim::tactical::BeaconState& beacon) {
    if (entry.message.payload.target != net::MatchPingTarget::battle_attribution || entry.player != beacon.player) return false;
    const auto x = scene::fixed_from_binary32(entry.message.payload.point[0]);
    const auto y = scene::fixed_from_binary32(entry.message.payload.point[1]);
    return x && y && x.value() == beacon.position.x && y.value() == beacon.position.y;
}

} // namespace eawr::viewer
