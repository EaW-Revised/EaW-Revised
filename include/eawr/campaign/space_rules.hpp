#pragma once

#include "eawr/campaign/space_rule_inputs.hpp" // include-guard: keep
#include "eawr/campaign/space_replay_rules.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <span>
#include <utility>
#include <vector>

namespace eawr::campaign {

struct SpaceRuleReturn {
    std::vector<ReturnedCredits> credits; // final GC balances under the ordinary space account contract
    std::vector<sim::tactical::CampaignUpgrade> upgrades; // retained on the conflict planet
};
[[nodiscard]] core::Result<SpaceRuleReturn> space_rule_return(const sim::tactical::TacticalSetup& setup,
    const units::UnitTables& tables, std::span<const sim::tactical::EconomyView> accounts);
// WGT-84: `before` holds the pads' children before the step that led to `fight`; `gone` names every unit that left in it with
// its killer or its leave marker (a sale has no row).
[[nodiscard]] TacticalBuiltChanges tactical_built_changes(const units::UnitTables& tables,
    std::span<const battle::MapPlacement> placements, const sim::tactical::TacticalSession& fight,
    std::span<const sim::tactical::StandingPadChild> before,
    std::span<const std::pair<sim::EntityId, sim::tactical::PlayerId>> gone);
// GHUD-S88: every player's collected salvage as the battle result keeps it, ascending player ID, zero tallies included.
[[nodiscard]] std::vector<ReturnedCredits> collected_salvage(std::span<const sim::tactical::PlayerEconomy> ledgers);
// WGT-30: records in the battle's setup whether the campaign runs over a network, who fights, and whether the conflict switches the
// overwhelming-odds rule off (a corruption mission or a tutorial battle). A battle on one machine records nothing, so its bytes
// and hashes stay as they were.
void record_network_conflict(ConflictRecord& record, bool network);
// WGT-33/WGA-52: scene/provider supplies the ordinary template/XML; this binds GC context.
void configure_space_ai(script::foc::AiSetup& ai, const ConflictRecord& conflict);

} // namespace eawr::campaign
