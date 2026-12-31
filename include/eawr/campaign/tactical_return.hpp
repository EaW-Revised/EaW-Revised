#pragma once

#include "eawr/sim/galactic/scoring.hpp"
#include "eawr/campaign/conflict.hpp"
#include "eawr/sim/galactic/hero_return.hpp"
#include "eawr/sim/galactic/session.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <map>
#include <optional>

namespace eawr::campaign {
struct TacticalReturnState {
    std::vector<sim::galactic::HeroReturnRecord> heroes;
    std::vector<std::pair<sim::EntityId, std::uint32_t>> structure_markers;
    struct PlanetUpgrade {
        sim::galactic::PlanetId planet{};
        ReturnedUpgrade upgrade;
        friend bool operator==(const PlanetUpgrade&, const PlanetUpgrade&) = default;
    };
    std::vector<PlanetUpgrade> upgrades;
    friend bool operator==(const TacticalReturnState&, const TacticalReturnState&) = default;
};
// Transient at the tactical barrier. Members are persistent passenger IDs in cargo order.
struct LandCompanyStrength {
    sim::EntityId transport{};
    sim::galactic::PlayerId owner{};
    sim::galactic::TypeId company{};
    std::vector<sim::galactic::TypeId> members; // authored order, empty when excluded from regrouping
    std::vector<sim::galactic::FleetMember> living;
    std::vector<sim::galactic::BattleKiller> fallen;
    sim::galactic::TypeId support{};
};
[[nodiscard]] std::vector<LandCompanyStrength> land_company_strengths(const ConflictRecord&,
    const sim::galactic::GalacticSnapshot&, std::span<const sim::tactical::UnitState> survivors,
    const std::map<sim::EntityId, sim::tactical::PlayerId>& killers,
    const sim::tactical::CompanyReturnRules& rules = {});
[[nodiscard]] core::Result<void> regroup_after_auto_resolve(sim::galactic::GalacticSession&,
    sim::galactic::PlanetId, const sim::tactical::CompanyReturnRules&);
struct TacticalReturnPlan {
    BattleResult result;
    std::vector<sim::EntityId> destroyed;
    // WGP-98: the final-blow player of each destroyed identity, ascending id.
    std::vector<sim::galactic::BattleKiller> killers;
    // #8670 (WGT-12): identities a battle script despawned, ascending. They leave the galaxy like the destroyed ones but are
    // no loss: no scoring death, no loss story notice, no final blow. Never overlaps `destroyed`.
    std::vector<sim::EntityId> despawned;
    std::vector<sim::galactic::FleetId> retreat_fleets;
    // WGM-55: after a story battle that neither side won, the invader's fleets leave too (retreat_player is the defender).
    std::vector<sim::galactic::FleetId> invader_retreat_fleets{};
    // #7983: who holds the planet's orbit when a land battle's loser leaves the surface. The victor's transports land in the same
    // return, after that departure (WGM-60), so the return reads it before they leave their fleets.
    std::optional<sim::galactic::PlayerId> surface_orbit{};
    // WGM-62: a played land battle that a story linked asks for an own base before an own orbit.
    bool surface_base_first{};
    std::vector<sim::galactic::GalacticSession::CompanyArrival> arrivals{};
    std::vector<sim::EntityId> regroup_losses{};
};
struct MidBattleObject {
    sim::tactical::UnitState unit;
    sim::galactic::TypeId original_type{};
    bool reserve{};
};
using MidBattleReserveGather = std::function<core::Result<std::vector<ConflictForce>>() >;
// WAR-65: live tactical objects and currently unspent reserves, never the galaxy's stale roster.
[[nodiscard]] core::Result<std::vector<MidBattleObject>> collect_midbattle_objects(
    const ConflictRecord&, std::span<const sim::tactical::UnitState>, const MidBattleReserveGather&);
// WGT-37: find both spatial identities and recursively contained rider identities.
[[nodiscard]] bool tactical_force_alive(const ConflictForce&, std::span<const sim::tactical::UnitState>);
// FL-23: one squadron after a space battle: `group` is the same for squadrons of one owner and type, `live` its
// surviving craft of `total`.
struct SquadronStrength {
    sim::EntityId id{};
    std::uint64_t group{};
    std::uint32_t live{}, total{};
};
// `squadrons` in fleet order. A damaged squadron takes craft from later damaged ones of its group; still short, it is
// full again at `threshold` of its craft or more, and lost (live zero) below it.
void refill_squadrons(std::span<SquadronStrength> squadrons, sim::math::Fixed threshold);
// `story_victory`: the battle was decided by a story script's VICTORY reward.
[[nodiscard]] core::Result<TacticalReturnPlan> plan_tactical_return(const ConflictRecord&,
    BattleResult, const sim::galactic::GalacticSnapshot&, bool story_victory = false,
    std::span<const LandCompanyStrength> companies = {},
    sim::math::Fixed threshold = sim::math::Fixed::from_raw(sim::math::Fixed::scale / 2));
// WGM-55: the side the galaxy counts as beaten; the defender when a story battle's winner is neither side.
[[nodiscard]] inline sim::galactic::PlayerId beaten_side(const ConflictRecord& conflict, const sim::galactic::PlayerId winner) {
    return winner == conflict.defender ? conflict.invader : conflict.defender;
}
// The caller applies its political-control result first. This commits ordinary losses,
// trusted retreat movement and typed ledgers once at that same parent barrier.
[[nodiscard]] core::Result<void> apply_tactical_return(sim::galactic::GalacticSession&,
    const ConflictRecord&, const TacticalReturnPlan&, TacticalReturnState&, const sim::PartitionExecutor&);
// WST-134: what a linked mission's post-battle resolution does at its planet. Only a battle a human won applies one.
enum class LinkedResolution : std::uint8_t { none, retreat_player, retreat_ai, destroy_ai };
[[nodiscard]] LinkedResolution linked_resolution(const ConflictRecord&, sim::galactic::PlayerId winner,
    const sim::galactic::GalacticSnapshot&);
// Schedules one removed hero's return; `removed` lists every identity that leaves with it, ascending. Answers the
// companions lost with the hero.
using LinkedHeroLoss = std::function<core::Result<std::vector<sim::EntityId>>(const ConflictForce& hero,
    std::span<const sim::EntityId> removed)>;
// Runs after the ordinary return of the same battle.
[[nodiscard]] core::Result<void> apply_linked_resolution(sim::galactic::GalacticSession&, const ConflictRecord&,
    sim::galactic::PlayerId winner, const LinkedHeroLoss&, const sim::PartitionExecutor&);
[[nodiscard]] std::vector<InvasionOffer> tactical_invasion_offers(const ConflictRecord&,
    const BattleResult&, const sim::galactic::GalacticSnapshot&);
[[nodiscard]] std::vector<std::uint8_t> encode_tactical_return_state(const TacticalReturnState&);
[[nodiscard]] core::Result<TacticalReturnState> decode_tactical_return_state(std::span<const std::uint8_t>);
} // namespace eawr::campaign
