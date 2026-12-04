// Wiring contracts of the match chat in the two drivers (the pure functions the drivers feed the hub from): the skirmish
// alliance table from the agreed offer and setup, and the galactic roles and alliance from an agreed tick, through the
// galaxy, a battle, a seat that stays out and a recovered state. Only agreed data goes in, so every peer builds the same table.
#include "../support/check.hpp"
#include "galactic_lan_match.hpp"
#include "lan_match_internal.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <iostream>
#include <memory>
#include <optional>
#include <tuple>
#include <string>
#include <vector>

namespace {
namespace net = eawr::net;
namespace galactic = eawr::sim::galactic;
namespace tactical = eawr::sim::tactical;
namespace campaign = eawr::campaign;
namespace gb = eawr::presentation::godot_backend;
eawr::testing::Checker checker;
void expect(bool value, const std::string& message) { checker.check(value, message, std::cerr); }

net::SetupOffer offer_of(const std::vector<tactical::PlayerId>& players) {
    net::SetupOffer offer;
    for (std::size_t peer = 0; peer < players.size(); ++peer) {
        net::SetupSeat seat;
        seat.peer = static_cast<net::PeerIndex>(peer);
        seat.seat = eawr::sim::SeatId{static_cast<std::uint32_t>(peer + 1)};
        seat.player = players[peer];
        offer.seats.push_back(seat);
    }
    return offer;
}

std::vector<tactical::SnapshotPlayer> players_of(const std::vector<std::tuple<tactical::PlayerId, tactical::TeamId, bool>>& rows) {
    std::vector<tactical::SnapshotPlayer> players;
    for (const auto& [player, team, neutral] : rows) players.push_back(tactical::SnapshotPlayer{player, team, neutral, false});
    return players;
}

// SK 3: permuted ids, a shared owner, an unlisted player, a zero player.
void skirmish_alliance_follows_player_ids() {
    // Peers 0..7 -> players 7, 3, 9, 4, 5 (not in the setup), 0, 7 (shared with peer 0), 5 (shared with peer 4, unlisted).
    const auto offer = offer_of({7, 3, 9, 4, 5, 0, 7, 5});
    const auto players = players_of({{7, 1, false}, {3, 1, false}, {9, 2, false}, {4, 2, false}});
    const auto table = gb::lan_detail::skirmish_chat_alliance(offer, players);
    expect(table.allied(0, 1) && table.allied(1, 0), "players 7 and 3 share a team: allied, both ways");
    expect(table.allied(2, 3), "players 9 and 4 share a team: allied");
    expect(!table.allied(0, 2) && !table.allied(1, 3), "players on different teams are not allied");
    expect(table.allied(0, 6), "two peers of one listed player are allied");
    expect(!table.allied(6, 2), "the shared owner is not allied to the other team");
    for (net::PeerIndex other = 0; other < 8; ++other) {
        if (other != 4) expect(!table.allied(4, other), "an unlisted player is allied to nobody");
        if (other != 5) expect(!table.allied(5, other), "a zero player is allied to nobody");
    }
    expect(!table.allied(4, 7), "two peers of one UNLISTED player are not allied");
    // Team numbers alone never decide: the same PlayerIds under other team numbers give another table.
    const auto swapped = gb::lan_detail::skirmish_chat_alliance(offer, players_of({{7, 1, false}, {3, 2, false}, {9, 1, false}, {4, 2, false}}));
    expect(!swapped.allied(0, 1) && swapped.allied(0, 2) && swapped.allied(1, 3), "the table follows the agreed setup's teams");
}

// MM: no snapshot yet means no allies (fail closed); the first snapshot gives the relation; a later snapshot is followed.
void skirmish_alliance_fails_closed_then_follows_the_snapshot() {
    const auto offer = offer_of({1, 2, 3});
    const std::shared_ptr<const tactical::TacticalSnapshot> none;
    const auto before = gb::lan_detail::skirmish_chat_alliance(offer, none);
    for (net::PeerIndex a = 0; a < 3; ++a)
        for (net::PeerIndex b = 0; b < 3; ++b) expect(a == b || !before.allied(a, b), "before the first snapshot nobody is an ally");
    const auto make = [](bool neutral) {
        return std::make_shared<const tactical::TacticalSnapshot>(1, players_of({{1, 1, false}, {2, 1, neutral}, {3, 2, false}}),
            std::vector<tactical::TacticalInstance>{}, std::vector<tactical::Event>{});
    };
    const auto first = gb::lan_detail::skirmish_chat_alliance(offer, make(false));
    expect(first.allied(0, 1) && !first.allied(0, 2) && !first.allied(1, 2), "after the first snapshot the table is its relation");
    const auto later = gb::lan_detail::skirmish_chat_alliance(offer, make(true));
    expect(!later.allied(0, 1), "a later snapshot with a neutral flag is followed");
    expect(!(first == later) && !(before == first), "each snapshot's table differs, so the hub republishes");
}

// MM: two seated players on one team, one of them a neutral faction (pad_neutral_factions / the capture rules): never allied.
void skirmish_neutral_seat_is_not_an_ally() {
    const auto offer = offer_of({1, 2, 3});
    const auto table = gb::lan_detail::skirmish_chat_alliance(offer, players_of({{1, 1, false}, {2, 1, true}, {3, 1, false}}));
    expect(!table.allied(0, 1) && !table.allied(1, 2), "a neutral player on the same team is allied to nobody");
    expect(table.allied(0, 2), "the two non-neutral players on that team still are");
    const auto plain = gb::lan_detail::skirmish_chat_alliance(offer, players_of({{1, 1, false}, {2, 1, false}, {3, 1, false}}));
    expect(plain.allied(0, 1) && plain.allied(1, 2), "the same team without the neutral flag is allied: the flag is what decides");
}

campaign::GameTick tick_of(const std::vector<galactic::Seat>& seats, const std::vector<galactic::ControlRelation>& relations,
    const std::vector<galactic::BattleJoin>& joins, const std::shared_ptr<const tactical::TacticalSnapshot>& battle,
    const std::vector<campaign::BattleSeat>& battle_seats) {
    std::optional<galactic::SeatControlState> seat_control;
    if (!joins.empty()) {
        galactic::SeatControlState state;
        galactic::BattleRoleChoice choice;
        choice.joins = joins;
        state.battle = choice;
        seat_control = state;
    }
    galactic::PoliticalControlSetup control;
    control.relations = relations;
    campaign::GameTick tick;
    tick.galaxy = std::make_shared<const galactic::GalacticSnapshot>(0, galactic::GalacticClock{}, std::vector<galactic::GalacticPlayer>{},
        std::vector<galactic::Planet>{}, std::vector<galactic::Route>{}, std::vector<galactic::Fleet>{}, std::vector<galactic::GalacticEvent>{},
        std::nullopt, std::nullopt, std::shared_ptr<const galactic::MovementSetup>{}, seat_control, seats, std::nullopt, std::nullopt, control);
    tick.battle = battle;
    tick.battle_seats = battle_seats;
    return tick;
}

galactic::Seat human(std::uint32_t seat, std::uint32_t player) {
    galactic::Seat row;
    row.seat_id = eawr::sim::SeatId{seat};
    row.player = player;
    return row;
}

std::vector<net::PeerSeat> peers_of(std::size_t count) {
    std::vector<net::PeerSeat> peers;
    for (std::size_t i = 0; i < count; ++i) peers.push_back(net::PeerSeat{eawr::sim::SeatId{static_cast<std::uint32_t>(i + 1)}, true});
    return peers;
}

// GC 2: the galaxy relation, in the galaxy; one player (co-op) is allied; a recovered state reads the same rows.
void galactic_alliance_in_the_galaxy() {
    const auto peers = peers_of(5);
    const auto tick = tick_of({human(1, 11), human(2, 12), human(3, 13), human(4, 14), human(5, 13)},
        {{11, 12, true}, {12, 11, true}, {13, 14, false}, {14, 13, false}}, {}, nullptr, {});
    const auto table = gb::galactic_chat_alliance(peers, tick);
    expect(table.allied(0, 1), "an allied ControlRelation allies the two seats");
    expect(!table.allied(2, 3), "a relation that is not allied does not");
    expect(table.allied(2, 4), "two seats of one galactic player (co-op) are allied");
    expect(!table.allied(0, 2) && !table.allied(1, 4), "no relation: not allied");
    // A relation change flips the table, so the refresh on every alliance change is observable.
    const auto changed = tick_of({human(1, 11), human(2, 12), human(3, 13), human(4, 14), human(5, 13)},
        {{11, 12, false}, {12, 11, false}, {13, 14, true}, {14, 13, true}}, {}, nullptr, {});
    const auto flipped = gb::galactic_chat_alliance(peers, changed);
    expect(!flipped.allied(0, 1) && flipped.allied(2, 3), "an alliance change is a different table");
    auto roles = gb::galactic_chat_roles(peers, &tick);
    expect(roles.size() == 5 && roles[0] == net::ChatRole::player && roles[4] == net::ChatRole::player, "every may-submit seat is a player in the galaxy");
}

// SK/MM: in a battle the battle relation decides for both seats; neutral, unbound and observer seats ally with nobody and
// there is no fallback to the galaxy; the way back (galaxy -> battle -> galaxy) restores the galaxy relation.
void galactic_alliance_through_a_battle_and_back() {
    const auto peers = peers_of(6);
    const std::vector<galactic::Seat> seats{human(1, 11), human(2, 12), human(3, 13), human(4, 14), human(5, 13), human(6, 16)};
    // The galaxy: 13 and 14 allied, 11 and 12 not.
    const std::vector<galactic::ControlRelation> relations{{13, 14, true}, {14, 13, true}};
    const auto galaxy_only = tick_of(seats, relations, {}, nullptr, {});
    const auto before = gb::galactic_chat_alliance(peers, galaxy_only);
    expect(before.allied(2, 3) && !before.allied(0, 1), "before the battle: the galaxy relation");
    // The battle: players 1 and 2 on one team, 3 on the other, 4 neutral (team 2 as well), seat 5 has no battle row, seat 6 is
    // an observer row (player 0).
    auto battle = std::make_shared<const tactical::TacticalSnapshot>(1, std::vector<tactical::SnapshotPlayer>{
        {1, 1, false, false}, {2, 1, false, false}, {3, 2, false, false}, {4, 2, true, false}}, std::vector<tactical::TacticalInstance>{},
        std::vector<tactical::Event>{});
    const std::vector<campaign::BattleSeat> rows{{eawr::sim::SeatId{1}, 1}, {eawr::sim::SeatId{2}, 2}, {eawr::sim::SeatId{3}, 3},
        {eawr::sim::SeatId{4}, 4}, {eawr::sim::SeatId{6}, 0}};
    const auto in_battle = tick_of(seats, relations, {}, battle, rows);
    const auto during = gb::galactic_chat_alliance(peers, in_battle);
    expect(during.allied(0, 1), "in the battle: players on one battle team are allied, whatever the galaxy says");
    expect(!during.allied(2, 3), "in the battle: the galaxy alliance of seats 3 and 4 does not carry over (neutral player)");
    expect(!during.allied(2, 4) && !during.allied(3, 4), "a seat with no battle row is allied to nobody, not even its galaxy co-op partner");
    for (net::PeerIndex other = 0; other < 5; ++other) expect(!during.allied(5, other), "an observer row is allied to nobody");
    const auto roles = gb::galactic_chat_roles(peers, &in_battle);
    expect(roles[0] == net::ChatRole::player && roles[1] == net::ChatRole::player && roles[2] == net::ChatRole::player
        && roles[3] == net::ChatRole::player, "the seats bound to a battle player are players");
    expect(roles[4] == net::ChatRole::bystander && roles[5] == net::ChatRole::bystander, "no battle row and an observer row are bystanders");
    // Back in the galaxy: the galaxy relation again, every seat a player again.
    const auto after = gb::galactic_chat_alliance(peers, galaxy_only);
    expect(after == before, "galaxy -> battle -> galaxy: the galaxy relation returns");
    const auto back = gb::galactic_chat_roles(peers, &galaxy_only);
    for (const auto role : back) expect(role == net::ChatRole::player, "back in the galaxy every seat is a player");
}

// GC: a seat whose join says stay_out is a bystander (the agreed BattleRoleChoice), before the battle runs and after.
void stay_out_is_a_bystander() {
    const auto peers = peers_of(3);
    const std::vector<galactic::Seat> seats{human(1, 11), human(2, 12), human(3, 13)};
    const std::vector<galactic::BattleJoin> joins{{eawr::sim::SeatId{3}, galactic::BattleJoinSide::stay_out},
        {eawr::sim::SeatId{2}, galactic::BattleJoinSide::first}};
    const auto pending = tick_of(seats, {}, joins, nullptr, {});
    const auto roles = gb::galactic_chat_roles(peers, &pending);
    expect(roles[0] == net::ChatRole::player && roles[1] == net::ChatRole::player, "fighters and a seat that joined a side are players");
    expect(roles[2] == net::ChatRole::bystander, "a seat that stays out is a bystander");
    expect(gb::chat_stays_out(pending, eawr::sim::SeatId{3}) && !gb::chat_stays_out(pending, eawr::sim::SeatId{2}), "the stay-out source names exactly that seat");
    // An observer peer (may_submit false) is a bystander too.
    auto observers = peers;
    observers[1].may_submit = false;
    expect(gb::galactic_chat_roles(observers, &pending)[1] == net::ChatRole::bystander, "an observer peer is a bystander");
}
} // namespace

int main() {
    skirmish_alliance_follows_player_ids();
    skirmish_neutral_seat_is_not_an_ally();
    skirmish_alliance_fails_closed_then_follows_the_snapshot();
    galactic_alliance_in_the_galaxy();
    galactic_alliance_through_a_battle_and_back();
    stay_out_is_a_bystander();
    if (checker.failures == 0) std::cout << "Match chat wiring contracts passed\n";
    return checker.finish();
}
