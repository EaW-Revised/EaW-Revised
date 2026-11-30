#pragma once

// The four tactical-mode shapes a Skirmish_Automatic rule is tested over (#7856, #8858): the one place that builds a
// campaign-bound setup, so the radar, healing, jamming and ion rows cannot drift apart.
//
//   skirmish                    neither a native scene nor a campaign binding (single-player against an AI, or LAN)
//   single_player_campaign      native scene (multiplayer flag off) plus a campaign binding
//   multiplayer_campaign_scene  native scene (multiplayer flag on) only: the replay-parser shape
//   multiplayer_campaign_live   native scene (multiplayer flag on) plus a campaign binding: the live MP GC shape
//
// A campaign binding is valid only with matching economy rules: `create` refuses a setup whose campaign presence
// differs from `EconomyRules::campaign`, and `validate_setup` needs a shared allocator (`first_free_entity_id` above every
// setup entity) and one account with a bounded credit cap per campaign player. The binding is also recorded as a replay header, which needs a
// skirmish map record and the native source/battle roots (#8855's form). Pass `money` to `create` as the economy.

#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/replay.hpp"

#include <algorithm>
#include <array>
#include <string>

namespace campaign_shape {

enum class Mode { skirmish, single_player_campaign, multiplayer_campaign_scene, multiplayer_campaign_live };

inline constexpr std::array<Mode, 4> all_modes{Mode::skirmish, Mode::single_player_campaign,
    Mode::multiplayer_campaign_scene, Mode::multiplayer_campaign_live};

// Call after the setup's players and units are final: the accounts and the allocator are derived from them.
inline void bind(eawr::sim::tactical::TacticalSetup& setup, eawr::sim::tactical::EconomyRules& money, const Mode mode) {
    namespace tactical = eawr::sim::tactical;
    if (mode == Mode::skirmish) return;
    setup.native_scene = tactical::ReplayNativeScene{mode != Mode::single_player_campaign, {}, {}, {}};
    if (mode == Mode::multiplayer_campaign_scene) return;
    setup.campaign.emplace();
    eawr::sim::EntityId highest{};
    for (const auto& unit : setup.units) highest = std::max(highest, unit.entity_id);
    setup.first_free_entity_id = highest + 1;
    money.campaign = true;
    money.players.clear();
    for (const auto& player : setup.players) {
        tactical::EconomyPlayer account;
        account.player = player.player_id;
        account.credit_cap = eawr::sim::math::Fixed{};
        money.players.push_back(account);
    }
    setup.campaign->players = money.players;
    // The binding is recorded as a replay header, which needs the map record and the native content roots.
    setup.skirmish.emplace();
    setup.skirmish->map = "data/art/maps/campaign_shape_fixture.ted";
    setup.skirmish->map_sha256 = std::string(64, '0');
    setup.skirmish->victory_condition = 1;
    // One slot per commandable player, in setup order (the header check compares them); the first one is the human.
    for (const auto& player : setup.players)
        if (player.commandable()) setup.skirmish->slots.push_back({player.player_id, player.player_id == setup.players.front().player_id, {}, {}, {}});
    setup.native_scene->source_types = {"fixture"};
    setup.native_scene->battle_types = {"fixture"};
}

// True when the mode is a standalone skirmish: the only mode that admits a Skirmish_Automatic handler.
[[nodiscard]] inline constexpr bool admits_skirmish_automatic(const Mode mode) noexcept { return mode == Mode::skirmish; }

} // namespace campaign_shape
