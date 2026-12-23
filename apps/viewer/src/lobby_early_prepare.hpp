#pragma once

#include "skirmish_early_prepare.hpp"
#include "lan_match.hpp"

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::presentation::godot_backend {

// A LAN/online skirmish room's own preparation (at Ready, on the match's worker), kept until Start: one entry, for the
// choices it was built from. No wire or UI part; a key that differs at Start means the battle prepares as before.
class LobbyPreparation final : public LanBattlePreparation {
public:
    viewer::galactic::HeldPreparation<SkirmishEarlyRequest, SkirmishEarly> held;
    void drop() noexcept override { held.drop(); }
};

// The lobby builder's work: the setup to offer, keeping the prepared stages. Nothing when they cannot be prepared this way
// (the caller then builds the setup alone, and reports the failure it finds).
[[nodiscard]] inline std::optional<sim::tactical::TacticalSetup> prepare_lobby_battle(LobbyPreparation& kept,
    std::shared_ptr<const BattleContent> content, skirmish::FixtureOptions options, const std::uint64_t model_load_budget) {
    auto request = skirmish_early_request(std::move(content), std::move(options));
    request.model_load_budget = model_load_budget;
    request.multiplayer = true;
    const auto generation = kept.held.begin();
    const std::atomic<bool> running{false};
    auto early = prepare_skirmish_head(request, running);
    if (!early || !early->lobby_setup) return std::nullopt;
    auto setup = std::move(*early->lobby_setup);
    if (early->head) kept.held.keep(generation, std::move(request), std::move(*early));
    return setup;
}

// At Start: the finished handoff for exactly this request, else nothing; the room keeps nothing afterwards.
[[nodiscard]] inline std::shared_ptr<SkirmishHandoff> take_lobby_preparation(LanMatch& match, const SkirmishEarlyRequest& request) {
    const auto kept = std::static_pointer_cast<LobbyPreparation>(match.battle_preparation());
    if (!kept) return {};
    auto early = kept->held.take(request);
    if (!early) return {};
    std::promise<std::optional<SkirmishEarly>> ready;
    ready.set_value(std::move(early));
    return std::make_shared<SkirmishHandoff>(request, std::make_shared<std::atomic<bool>>(false), ready.get_future());
}

} // namespace eawr::presentation::godot_backend
