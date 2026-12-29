#pragma once

#include "eawr/sim/galactic/types.hpp"

#include <cstdint>
#include <cstddef>
#include <string_view>

// Galactic events: what one completed tick did, in the order its serial commits did it. They feed
// presentation, and later the Lua inbox and the AI; nothing reads them back into the galaxy.
// Galactic event kinds are their own number space, separate from the tactical EventKind.
namespace eawr::sim::galactic {

// WGP-53/54: qualified feedback at its committed gameplay owner. Runtime
// delivery only: these values are neither replay opcodes nor checkpoint state.
struct GalacticFeedbackNotice {
    enum class Kind { capture_reward, planet_corrupted, corruption_removed, enemy_approaching, planet_destroyed,
        corruption_success_voiced, // WGCH-09/128: direct corruption begun, or a corruption mission succeeded; `slot` is the 0-based choice
        corruption_failure_voiced, // WGM-81: a corruption mission failed; `slot` is the 0-based choice
        corruption_commencing_voiced, // a corruption mission was accepted and begins; `slot` is the 0-based choice
        slice_success, slice_failure, // WGP-204: the slicer ability's result (a Black Market purchase counts as a success)
        hack_success, sabotage_success, // WGP-204: a super weapon hack / a special-structure sabotage was carried out
        hero_respawned, // WGM-136: a due hero was placed; `source_type` is the scheduled type
        advisor_line, // WGUI-187-S8: an ability result or a planetary revolt queues an advisor line; see `advisor`
        ability_effect }; // WGP-50, WGCH-128/207: a carried-out sabotage, super weapon hack or credit siphon or a directly begun corruption, for every human it reaches; `ability` names which
    // WGUI-187-S8 (legacy #9823): which advisor line a `Kind::advisor_line` notice asks for. The viewer owns the wording (the
    // authored text keys) and the colour (the faction colour resolver of `colour_player`); the notice only names the case.
    enum class Advisor : std::uint8_t { none,
        slice_success, slice_captured, slice_lost_effort, slice_cheated, // the slicer's roll; `target_type` is the technology
        vigilance_failure, vigilance_prevented, // an auto-captured generic hero; `ability` names the action
        siphon_begin, removal_begin, // the begun action on `planet` (the planet owner's colour)
        neutralize_attacker, neutralize_victim, // a neutralization of `target_type` by `actor_type`
        planetary_revolt,
        sabotage_victim }; // a computer player's `actor_type` sabotaged the structure `target_type`; to the planet's owner
    Kind kind{};
    PlayerId player{};
    PlanetId planet{};
    std::size_t preceding_events{}; // committed tick events before this notice
    TypeId source_type{}; // authored effect owner, retained even when a supplied transport differs
    std::uint64_t logical_frame{};
    std::uint8_t slot{}; // the corruption_*_voiced kinds only: the chosen Corruption_N slot, N - 1
    PlayerId acting_player{}; // hack_success and sabotage_success: whose faction's cue `player` hears (WGP-204); a siphon's or corruption's ability_effect: the bearer's owner
    // `ability` also for `Kind::ability_effect`; the rest `Kind::advisor_line` only. `player` is the recipient (a human observer); `colour_player` is the player whose faction
    // colour the line takes (0: none, the Neutral faction). Runtime delivery like the rest of the notice: never saved or hashed.
    Advisor advisor{};
    AbilityKind ability{};
    PlayerId colour_player{};
    // A siphon's or corruption's `Kind::ability_effect` names its bearer's type in `actor_type` too.
    TypeId actor_type{}, target_type{}; // current types: the acting hero, and the technology / the neutralized hero / the sabotaged structure
};

enum class GalacticEventKind : std::uint8_t {
    ability_prepared = 44, // request identity only; observer facts are published separately
    ability_settled = 45,
    ability_cancelled = 46,
    corruption_removal_started = 47, // subject planet, value current source type; producer is the acting seat
    gambling_income_sampled = 36, // source, value: signed Q24 contribution
    black_market_purchased = 42, // subject current buyer, value independent market item
    formation_land = 43, // WGA-413: actor/planet notification, even on failed link
    command_executed = 1,
    command_rejected = 2,
    planet_owner_changed = 3,
    fleet_orbit_changed = 4,
    fiscal_cycle_completed = 5, // WGM-03, WGEP-01; value: the new cycle number
    galaxy_paused = 6,          // WGM-05: the first pause only
    galaxy_resumed = 7,         // WGM-06: the decrement to zero only
    speed_changed = 8,          // pacing only; value: the Q24 raw factor, subject: 0 strategic, 1 tactical
    save_requested = 9, // coordinator-reserved; value: signed requested slot as raw bits
    save_rejected = 10, // coordinator-reserved
    load_fixup_completed = 11, // coordinator-reserved; subject: pending battle, value: autosave
    fleet_created = 12, // coordinator-reserved; subject fleet, value planet
    fleet_destroyed = 13, // coordinator-reserved
    member_attached = 14, // coordinator-reserved; subject member, value fleet
    member_detached = 15, // coordinator-reserved; subject member, value former fleet
    fleet_slot_changed = 16, // coordinator-reserved; subject fleet, value slot
    movement_begin = 17, // coordinator-reserved; subject fleet, value final planet
    movement_finished = 18, // coordinator-reserved; value arrival planet
    movement_canceled = 19, // coordinator-reserved
    movement_bounced = 20, // coordinator-reserved; value inaccessible planet
    movement_conflict = 21, // coordinator-reserved; potential conflict seam, not admission
    production_started = 22, // subject planet, value type, sequence build identity
    production_completed = 23,
    production_cancelled = 24,
    land_conflict_requested = 25, // validated defended landing; no surface mutation (WGM-39/42)
    combat_imminent = 26, // WGM-43, announcement stage
    planet_combat_begin = 27,
    conflict_pending = 28,
    child_battle_selected = 29,
    auto_resolve_won = 30, // WAR-59; subject planet, value winning player
    auto_resolve_lost = 31, // WAR-59; subject planet, value losing player
    victory_pending = 39, // subject winning player, value condition
    victory_matured = 40, // presentation boundary
    victory_rejected = 41,
    auto_resolve_completed = 32, // subject conflict, value winner
    planet_discovered = 33, // subject planet, value observer player
    intelligence_refreshed = 34, // subject planet, value observer player
    discovery_feedback = 35, // one per nonzero service pass with new discovery
    seat_removed = 48, // #11147: the host removed a departed player; subject: that seat
};

enum class GalacticRejectReason : std::uint8_t {
    none = 0,
    unknown_subject = 1, // the command names no object of the kind it acts on
    unknown_value = 2,   // the player or planet it names does not exist
    not_authorized = 3,  // the seat's player does not own the object (ADR-020)
    inactive_seat = 4,   // the issuing seat has left
    not_paused = 5,      // a resume with no pause to undo (WGM-06)
    paused = 6, // coordinator-reserved; WGM-07 management admission
    invalid_membership = 7, // coordinator-reserved
    incompatible_location = 8, // coordinator-reserved
    movement_ability_required = 9, // coordinator-reserved
    resource_limit = 10, // coordinator-reserved
    invalid_path = 11, // coordinator-reserved
    cannot_depart = 12, // coordinator-reserved
    movement_blocked = 13, // coordinator-reserved
    victory_unavailable = 20, // coordinator-reserved
    production_admission = 14, // value: ProductionAdmission
    insufficient_credits = 15, // the mover cannot pay the bribe admission cost of the path (WGM-84)
    observer_input = 18, // invalid source, clock or supplied observer facts
    // #6120: hero neutralization refuses for a reason the player can be told.
    neutralize_unavailable = 21, // the ability is off, or the planet holds a hackable superweapon
    neutralize_no_hero = 22,     // no other player's hero stands in orbit or on the ground of that planet
    neutralize_allied_hero = 23, // every hero there belongs to an ally of the neutralizer
    neutralize_not_targetable = 24, // heroes stand there but none has a neutralization price or permits this actor
    // #7426: a human player's hero menu is only shown for a planet that player has discovered, so the host refuses to
    // open one on an undiscovered planet instead of holding a preparation nobody can see or cancel.
    // The exception is a neutralizer that a script activates (WGCH-223, #11418): its menu opens, and is shown, there too.
    ability_target_undiscovered = 25,
    // #8157: a black-market preparation refuses for the reason the player can be told. The prepare step tests the causes in
    // this order (the offer predicate of WGEP-58), so each refusal names the first test that failed.
    market_not_opposing_planet = 26, // the planet belongs to the buyer or to an ally
    market_owner_not_playable = 27,  // the planet's owner is not a playable faction (neutral planet)
    market_cannot_host = 28,         // the planet authors no Black Market corruption choice
    market_other_corruption = 29,    // the planet already carries another corruption type
    market_not_established = 30,     // the planet could host a market but has not been given the Black Market corruption
    market_nothing_to_offer = 31,    // every test passed but the owner faction registers no market item
    // #8157: the generic "unknown value" no longer stands in for these ability refusals.
    ability_not_usable_here = 32, // a drop of a hero whose abilities list no kind that qualifies on that planet
    ability_unavailable = 33,     // the hero has no such ability, no ability host, or no buyer row
    ability_disabled = 34,        // the ability is switched off or cancelled by a story or script
    market_cannot_price = 35,     // a displayed tech value or an offer price left its numeric range while the menu was prepared
};

// One event. `producer` is the seat whose command produced it; `subject` the object it is
// about; `sequence` the producing command's sequence; `value` the new owner or orbit planet.
struct GalacticEvent {
    std::uint64_t tick{};
    GalacticEventKind kind{GalacticEventKind::command_executed};
    SeatId producer{};
    EntityId subject{};
    std::uint64_t sequence{};
    std::uint64_t value{};
    GalacticRejectReason reason{GalacticRejectReason::none};
    friend constexpr bool operator==(const GalacticEvent&, const GalacticEvent&) noexcept = default;
};

[[nodiscard]] std::string_view to_string(GalacticEventKind kind) noexcept;
[[nodiscard]] std::string_view to_string(GalacticRejectReason reason) noexcept;

} // namespace eawr::sim::galactic
