#include "lan_match_internal.hpp"

#include "eawr/platform/cheat_announcement.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <span>

// #9181: the skirmish driver's side of the match chat (docs/net-match-chat.md, docs/ui/mp-chat-window.md).
// The hub owns the service, the alliance table, the roles and the clock; this file only feeds it from the admitted match:
// seat -> PlayerId (the SetupOffer), names and colours (the staged lobby), teams (the agreed TacticalSetup).

namespace eawr::presentation::godot_backend::lan_detail {

namespace {
// Skirmish seats are all players: the staged roster has no observer seat (SK 12-02). A match with observers would
// list them here from the same offer on every peer.
std::vector<net::ChatRole> skirmish_chat_roles(std::size_t seats) { return std::vector<net::ChatRole>(seats, net::ChatRole::player); }
} // namespace

// SK 3 / GC 2 / MM: the alliance is the relation of the two seats' PlayerIds in the running session, the very rows
// players_allied reads (SnapshotPlayer: team and the neutral flag the session derived from the capture rules and faction data),
// never the lobby team and never the peer index. The offer maps each peer to its PlayerId; two peers of one listed PlayerId
// (shared owner) are allied; players on one team are allied unless one is neutral; a seat whose PlayerId is zero or not listed
// is allied to nobody.
net::ChatAllianceTable skirmish_chat_alliance(const net::SetupOffer& offer, std::span<const tactical::SnapshotPlayer> players) {
    std::vector<tactical::SnapshotPlayer> ordered(players.begin(), players.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& left, const auto& right) { return left.player_id < right.player_id; });
    net::ChatAllianceTable table(offer.seats.size());
    for (std::size_t i = 0; i < offer.seats.size(); ++i)
        for (std::size_t j = i + 1; j < offer.seats.size(); ++j) {
            const auto& left = offer.seats[i];
            const auto& right = offer.seats[j];
            if (left.peer >= offer.seats.size() || right.peer >= offer.seats.size() || left.peer == right.peer) continue;
            table.set(left.peer, right.peer, left.player != 0 && right.player != 0 && tactical::players_allied(ordered, left.player, right.player));
        }
    return table;
}

// The same relation from the session's published snapshot; none yet means no allies.
net::ChatAllianceTable skirmish_chat_alliance(const net::SetupOffer& offer, const std::shared_ptr<const tactical::TacticalSnapshot>& snapshot) {
    return snapshot ? skirmish_chat_alliance(offer, snapshot->players()) : net::ChatAllianceTable(offer.seats.size());
}

void TcpLanMatch::attach_chat(platform::LiveStepContext& context, const std::uint64_t now) {
    const auto& offer = setup_result().offer();
    if (offer.seats.size() < 2) return;
    const net::PeerIndex self = lobby_stream_ ? lobby_stream_->self() : io_->transport.self();
    if (self >= offer.seats.size()) return;
    if (!chat_) {
        net::MatchChatHub::Options options;
        options.self = self;
        options.host = 0; // the staged roster's host is position 0 (host first, admission order)
        options.roles = skirmish_chat_roles(offer.seats.size());
        chat_ = std::make_shared<net::MatchChatHub>(std::move(options));
    }
    std::vector<net::MatchPingService::Seat> ping_seats(offer.seats.size());
    for (const auto& seat : offer.seats)
        if (seat.peer < ping_seats.size()) ping_seats[seat.peer] = {seat.player, false, true, seat.seat.value};
    chat_->set_ping_roster(std::move(ping_seats));
    std::vector<net::ChatSeatLabel> labels;
    for (net::PeerIndex position = 0; position < offer.seats.size(); ++position) {
        net::ChatSeatLabel label{seat_name(position), position};
        if (last_lobby_state_ && position < last_lobby_state_->snapshot.seats.size())
            label.colour_index = last_lobby_state_->snapshot.seats[position].selection.colour;
        labels.push_back(std::move(label));
    }
    chat_->set_seat_labels(std::move(labels));
    // The relation comes from the session being handed off to (its published snapshot, neutral flags included). Until real rows
    // exist nobody is an ally (fail closed); chat_refresh() fills the table from the first snapshot and follows every change.
    const std::shared_ptr<const tactical::TacticalSnapshot> snapshot = context.snapshot ? context.snapshot() : nullptr;
    chat_snapshot_ = snapshot;
    chat_->set_alliance(skirmish_chat_alliance(offer, snapshot)); // refreshed at every handoff (start, rejoin)
    chat_->attach(core_session(), now);
    net::ActiveMatchChat::publish(chat_);
}

// Simulation thread, once per drive: the alliance table follows the live snapshot's relation when the snapshot moves.
void TcpLanMatch::chat_refresh(platform::LiveStepContext& context) {
    if (!chat_ || !context.snapshot) return;
    chat_announce_cheats(context);
    const auto snapshot = context.snapshot();
    if (snapshot == chat_snapshot_) return;
    chat_snapshot_ = snapshot;
    chat_->set_alliance(skirmish_chat_alliance(setup_result().offer(), snapshot));
}

// DC-7 #8374: one local "<player> used <cheat>" line per executed debug command, read off the battle's recorded commands, so
// every peer derives the same lines from the same agreed input and nothing is sent. A command the execution refused is not
// announced (the session's own result of the command's tick, never a later look at its events).
void TcpLanMatch::chat_announce_cheats(platform::LiveStepContext& context) {
    if (!chat_ || !context.snapshot || !context.debug_uses) return;
    const auto snapshot = context.snapshot();
    if (!snapshot || snapshot->debug_use().count <= announced_cheats_) return; // the cheap tally first: no scan in a clean battle
    const auto& offer = setup_result().offer();
    const auto records = context.debug_uses(announced_cheats_);
    announced_cheats_ = platform::announce_executed_cheats(*chat_, records,
        [&offer](const tactical::PlayerId player) -> std::optional<net::PeerIndex> {
            for (const auto& seat : offer.seats)
                if (seat.player == player && seat.peer < offer.seats.size()) return seat.peer;
            return std::nullopt;
        }, announced_cheats_);
}

void TcpLanMatch::chat_departed(const net::PeerIndex position) {
    if (chat_) chat_->depart(position);
}

} // namespace eawr::presentation::godot_backend::lan_detail
