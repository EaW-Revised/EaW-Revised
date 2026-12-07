#pragma once

// DC-7 #8374: the per-cheat chat announcement, shared by a live multiplayer battle and a watched replay.
//
// Every debug command the battle APPLIED (TacticalSession::debug_use_records, `accepted`) becomes ONE local
// "<player> used <verb>" system line in the match chat hub. A command the execution refused, or whose result the session never
// saw, is never announced. The result is the simulation's own, taken when the command's tick committed, so it does not depend on
// when or how fast a viewer asks (a replay watcher whose presentation stalled announces exactly what a live peer does). The
// lines are derived from the recorded command alone, so every peer and a replay watcher derive the same ones; nothing is sent,
// stored or hashed.

#include "eawr/net/match_chat_hub.hpp"
#include "eawr/sim/tactical/types.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace eawr::platform {

// `records` come from debug_use_records(cursor), all executed commands. `seat_of` names the chat seat of an issuing player
// (nullopt: no seat, no line). Returns the new cursor (the next ordinal to announce); a refused record is passed over.
template <class SeatOf>
[[nodiscard]] std::uint64_t announce_executed_cheats(net::MatchChatHub& hub, const std::span<const sim::tactical::DebugUseRecord> records,
    const SeatOf& seat_of, std::uint64_t cursor) {
    for (const auto& use : records) {
        if (use.ordinal < cursor) continue;
        cursor = use.ordinal + 1;
        if (!use.accepted) continue;
        if (const std::optional<net::PeerIndex> seat = seat_of(use.player)) hub.announce_cheat(*seat, use.ordinal + 1, std::string(use.verb));
    }
    return cursor;
}

} // namespace eawr::platform
