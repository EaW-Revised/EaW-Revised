#pragma once

#include "galactic_lan_hud.hpp"
#include "galactic_launch.hpp"
#include "eawr/net/transport.hpp"

#include <algorithm>
#include <memory>
#include <utility>

namespace eawr::viewer::galactic {
// Shared by the viewer constructor and engine-free launch contracts.
template<class Options>
void apply_lobby_launch(Options& options,
    std::shared_ptr<presentation::godot_backend::GalacticLaunch> launch) {
    options.campaign = launch->options.campaign;
    options.seat = launch->seat;
    options.lan_match = launch->match;
    options.lan_door = launch->door;
    options.lan_players.clear();
    options.lan_factions.clear();
    for (const auto& row : launch->options.rows)
        options.lan_factions.push_back({row.player, row.faction, row.dropout == sim::galactic::FactionControl::passive ? "nobody plays the faction" : "the computer plays the faction"});
    for (const auto& seat : launch->roster.seats) {
        // The match numbers its peers by roster position (host first). LobbySeat::peer is the staging slot, which has gaps
        // once a guest has left the room, so it never identifies a player here.
        const auto peer = static_cast<net::PeerIndex>(options.lan_players.size());
        const bool coop = std::count_if(launch->roster.seats.begin(), launch->roster.seats.end(),
            [&](const auto& other) { return other.player == seat.player; }) > 1;
        const auto faction = std::find_if(options.lan_factions.begin(), options.lan_factions.end(), [&](const auto& other) { return other.player == seat.player; });
        options.lan_players.push_back({peer, seat.seat, seat.selection.name, seat.selection.faction,
            coop ? std::string(lan_shared_departure) : faction != options.lan_factions.end() ? faction->departure_control : "the computer plays the faction", seat.player});
    }
    options.lan_start = std::move(launch);
}
} // namespace eawr::viewer::galactic
