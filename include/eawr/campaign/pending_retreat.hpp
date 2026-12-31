#pragma once

#include "eawr/campaign/conflict.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include "eawr/sim/tactical/retreat.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace eawr::campaign {

// DEV-43 (#9634): Retreat at the pending-battle prompt. FoC offers no retreat there (only Fight and Auto-Resolve); this is a
// Revised feature. The choice is a session command (PendingBattleRetreat, session opcode 22) that every peer decides from the
// agreed state at the same tick. It withdraws the choosing side exactly as a completed in-battle space retreat does, without a
// battle: the same eligibility gates (WR-43), the same destination (WGM-61/63/198: the nearest eligible planet, not the origin),
// the same per-unit attrition draws (WGT-36/43), and the same return commit (plan_tactical_return / apply_tactical_return).

enum class PendingRetreatRefusal : std::uint8_t {
    none,
    unavailable,        // no rules provider is installed for this conflict's layer, or it refused the conflict
    not_pending,        // no open Fight / Auto-Resolve prompt for this conflict (or its Fight was already chosen)
    not_a_side,         // the seat is not an active human of a fighting side
    already_chose,      // the side already answered the prompt (multiplayer: waiting for the opponent)
    faction,            // WR-87: a non-playable faction may not retreat
    tutorial,           // WR-43: tutorial permission
    enemy_interdict,    // WIN-03 / #9634: an enemy unit of this battle carries an INTERDICT ability or an enabled retreat-prevention ability
    own_prevention,     // WRP-02: a unit of the side's own carries a retreat-prevention modifier
    superweapon,        // WR-43: the side owns the battle's tactical superweapon
    nothing_to_retreat, // the side has no unit that can leave (WR-45: locomotor, hyperspace, engines)
    room_off,      // a multiplayer room whose rules do not offer Retreat at the prompt (the host's room rule, off by default)
};

// The facts one fighting side contributes. Value data derived from the effective XML by the host's rules provider, never from
// a name list: an INTERDICT ability or an enabled retreat-prevention ability (WRP-01) makes `enemy_source` the first enemy
// force that carries it (#9634: the enemy's retreat is disabled); the retreat-prevention ability also sets `own_prevention`
// for its bearer's side (WRP-02/04: the in-battle gate refuses the bearer's own retreat too).
struct PendingRetreatSide {
    sim::galactic::PlayerId player{};
    bool playable{true}, tutorial_allowed{true};
    bool own_prevention{}, owns_superweapon{};
    sim::EntityId enemy_source{};
    // #10517 (owner feature, DEV-43): the side holds something a space retreat gives up: its station or a deployed object that is not
    // in the retreat roster (`pending_retreat_forfeits`). With no unit that can leave, the Retreat is a forfeit of those.
    bool forfeit_assets{};
    sim::math::Fixed countdown_seconds{}; // WR-86, before the tactical frame conversion
    friend bool operator==(const PendingRetreatSide&, const PendingRetreatSide&) = default;
};
struct PendingRetreatRules {
    std::vector<PendingRetreatSide> sides; // the two fighting players
    sim::math::Fixed attrition_factor{};   // GameConstants Space_Retreat_Attrition_Factor (WGT-36)
    // WGT-43: Retreat_Loss_Mitigation producers are battle abilities; none is live before a battle, so this is empty.
    std::vector<sim::tactical::RetreatProtection> protection;
    std::vector<sim::tactical::RetreatActor> actors; // the WGT-36 roster in source (force) order
    friend bool operator==(const PendingRetreatRules&, const PendingRetreatRules&) = default;
};

// #10517 / WR-47: a completed space retreat leaves behind, and destroys, the retreating side's deployed objects that are not in
// the retreat roster (an orbital station, a unit that cannot hyperspace), and the planet's starbase when the side owns it. This is
// the one rule for both the prompt's gate (is there something to forfeit?) and its execution (what is given up). `in_roster` says
// whether the force leaves with the retreat. Land layers give nothing up (LC-77).
[[nodiscard]] inline bool pending_retreat_left_behind(const ConflictRecord& conflict, const ConflictForce& force,
    const sim::galactic::PlayerId player, const bool in_roster) {
    return conflict.layer == BattleLayer::space && force.owner == player && !force.destroy_after_tactical
        && (force.role == ForceRole::deployed || force.role == ForceRole::escort || force.role == ForceRole::orbital) && !in_roster;
}
// The planet's starbase stands in the battle as its station; the retreating owner's station goes with the retreat (RP-09 / WR-51),
// whatever its force role.
[[nodiscard]] inline bool pending_retreat_station_of(const ConflictRecord& conflict, const ConflictForce& force,
    const sim::galactic::PlayerId player) {
    return conflict.layer == BattleLayer::space && conflict.station && force.id == conflict.station
        && (force.owner == player || conflict.station_owner == player || (!conflict.station_owner && conflict.defender == player));
}
// Whether a retreat of `player` gives anything up, which makes it a forfeit for a side with no unit that can leave.
[[nodiscard]] inline bool pending_retreat_forfeits(const ConflictRecord& conflict, const sim::galactic::PlayerId player) {
    // #13093: the planet's station counts by its owner and level. Only a chosen Fight makes the force that stands for it.
    if (conflict.layer == BattleLayer::space && conflict.station_level
        && (conflict.station_owner ? conflict.station_owner : conflict.defender) == player) return true;
    return std::any_of(conflict.forces.begin(), conflict.forces.end(), [&](const auto& force) {
        return pending_retreat_left_behind(conflict, force, player, false) || pending_retreat_station_of(conflict, force, player);
    });
}

[[nodiscard]] constexpr const char* to_string(const PendingRetreatRefusal refusal) noexcept {
    switch (refusal) {
    case PendingRetreatRefusal::none: return "none";
    case PendingRetreatRefusal::unavailable: return "unavailable";
    case PendingRetreatRefusal::not_pending: return "not_pending";
    case PendingRetreatRefusal::not_a_side: return "not_a_side";
    case PendingRetreatRefusal::already_chose: return "already_chose";
    case PendingRetreatRefusal::faction: return "faction";
    case PendingRetreatRefusal::tutorial: return "tutorial";
    case PendingRetreatRefusal::enemy_interdict: return "enemy_interdict";
    case PendingRetreatRefusal::own_prevention: return "own_prevention";
    case PendingRetreatRefusal::superweapon: return "superweapon";
    case PendingRetreatRefusal::nothing_to_retreat: return "nothing_to_retreat";
    case PendingRetreatRefusal::room_off: return "room_off";
    }
    return "unknown";
}

// What the prompt shows for one seat's side. `offered` means the command would be accepted at this instant; otherwise `refusal`
// names why (the button's disabled tooltip) and `source` is the enemy unit that blocks it (enemy_interdict) or zero.
struct PendingRetreatOffer {
    bool offered{};
    PendingRetreatRefusal refusal{PendingRetreatRefusal::not_pending};
    sim::EntityId source{};
    friend bool operator==(const PendingRetreatOffer&, const PendingRetreatOffer&) = default;
};

// The rules gate for `player`. The in-battle gate (tactical retreat_eligibility) is reused as is; the two things that cannot
// apply without a battle are stated here, not guessed: there is no opening lockout (no battle clock has started) and the
// multiplayer-tactical exclusion (WR-42) is lifted, because the owner asked for the choice in multiplayer (DEV-43).
// `roster` receives the eligible retreating units (WR-45, source order) when the gate passes.
[[nodiscard]] inline PendingRetreatOffer pending_retreat_gate(const PendingRetreatRules& rules, const sim::galactic::PlayerId player,
    std::vector<sim::EntityId>* roster = nullptr) {
    using sim::tactical::RetreatRefusal;
    const auto side = std::find_if(rules.sides.begin(), rules.sides.end(), [&](const auto& row) { return row.player == player; });
    if (side == rules.sides.end()) return {false, PendingRetreatRefusal::not_a_side, 0};
    sim::tactical::RetreatRules gate_rules;
    gate_rules.campaign = true;
    for (const auto& row : rules.sides) {
        sim::tactical::RetreatPlayer entry; entry.player = row.player; entry.countdown_frames = 1;
        entry.playable = row.playable; entry.tutorial_allowed = row.tutorial_allowed;
        gate_rules.players.push_back(entry);
    }
    std::sort(gate_rules.players.begin(), gate_rules.players.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
    sim::tactical::RetreatGate gate;
    gate.prevention = side->own_prevention || side->enemy_source != 0;
    gate.superweapon = side->owns_superweapon;
    sim::tactical::RetreatState state;
    const auto refusal = sim::tactical::request_retreat(gate_rules, state, player, sim::tactical::RetreatAction::start, 0, gate, rules.actors);
    switch (refusal) {
    case RetreatRefusal::none: break;
    case RetreatRefusal::faction: return {false, PendingRetreatRefusal::faction, 0};
    case RetreatRefusal::tutorial: return {false, PendingRetreatRefusal::tutorial, 0};
    case RetreatRefusal::prevention:
        return side->enemy_source ? PendingRetreatOffer{false, PendingRetreatRefusal::enemy_interdict, side->enemy_source}
                                  : PendingRetreatOffer{false, PendingRetreatRefusal::own_prevention, 0};
    case RetreatRefusal::superweapon: return {false, PendingRetreatRefusal::superweapon, 0};
    default: return {false, PendingRetreatRefusal::unavailable, 0};
    }
    // #10517: a side with no unit that can leave but a station or another object to give up may still retreat: it forfeits them.
    if (state.actors.empty() && !side->forfeit_assets) return {false, PendingRetreatRefusal::nothing_to_retreat, 0};
    if (roster) *roster = state.actors;
    return {true, PendingRetreatRefusal::none, 0};
}

} // namespace eawr::campaign
