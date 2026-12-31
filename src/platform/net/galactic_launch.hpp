#pragma once

#include "galactic_lan_match.hpp"
#include "galactic_seat_door.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/net/lobby_session.hpp"
#include "eawr/platform/live_game_session.hpp"

#include <span>

namespace eawr::campaign { class CampaignSetupPlan; }
namespace eawr::presentation::godot_backend {

// The exact local owner and display identities of a committed Galactic Conquest room.
// Simulation types remain opaque to the viewer's launch routing.
struct GalacticLaunch {
    net::GalacticLobbyOptions options;
    // The level ("easy", "normal", "hard"; empty when the campaign names none) the agreed options.difficulty stands for (#8071).
    std::string difficulty_level;
    net::LobbySnapshot roster;
    std::uint32_t seat{};
    std::shared_ptr<GalacticLanMatch> match;
    std::shared_ptr<GalacticSeatDoor> door; // the host only: who asks to join the running game
    std::shared_ptr<const campaign::CampaignSetupPlan> plan;
    std::shared_ptr<platform::PreparedLiveAgreement> owner;
    // #6012: the campaign a save of this game records; a save made on this start path has no prepared campaign to read it from.
    std::optional<platform::LiveSaveCampaignSource> saved_campaign;
    // #9796: who holds each logical seat now (the room's players by name, plus the names a loaded save already recorded for seats
    // nobody in this room holds); every save of this game writes it as a side record so the next load seats the same players.
    std::vector<platform::LiveSaveSeating> seating;
    [[nodiscard]] const sim::galactic::GalacticSetup& layout() const;
    // #9794: the live seat table of the agreed session (what the lobby checked before Start), not the setup's starting table.
    [[nodiscard]] std::span<const sim::galactic::Seat> seats() const;
    // Startup-owner reads before start(); active scenes consume LiveGameSession::frame(seat).
    [[nodiscard]] std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot() const;
    [[nodiscard]] std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot(sim::galactic::SeatId) const;
    // #9637: empty when the seat can open the campaign scene; else the seat, its player and faction, why not and the rows checked.
    [[nodiscard]] std::string view_problem(sim::galactic::SeatId) const;
    [[nodiscard]] bool native_ai_installed() const;
    std::shared_ptr<const platform::CampaignServiceConfiguration> services;
    std::function<net::GalacticRecoveryWorker::Restore(std::size_t)> recovery_factory;
    std::function<core::Result<void>()> finish_load_transport;
    [[nodiscard]] core::Result<std::unique_ptr<platform::LiveGameSession>> start(platform::LiveGameSession::Options) const;
};

} // namespace eawr::presentation::godot_backend
