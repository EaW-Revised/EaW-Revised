#pragma once

#include "eawr/sim/galactic/auto_resolve_selection.hpp"
#include "eawr/sim/galactic/corruption_model.hpp"

#include "eawr/core/result.hpp"
#include "eawr/sim/commands.hpp"
#include "eawr/sim/seat.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/galactic/observer_types.hpp"
#include "eawr/sim/galactic/shared_rows.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <limits>
#include <span>
#include <string_view>
#include <string>
#include <vector>

// The galactic simulation's setup and object types (ADR-012, docs/galactic-architecture.md
// section 1). Planets, trade routes and fleets share one stable-ID space: nonzero, never reused,
// handed out by one allocator per game session (ADR-014), so a ship keeps its ID from the galaxy
// into a battle and back.
namespace eawr::sim::galactic {

using PlayerId = std::uint32_t;
using sim::SeatId;
using sim::SeatKind;
using HumanSideId = std::uint32_t;
using FactionId = std::uint32_t;
using TypeId = std::uint64_t;
using PlanetId = EntityId;
using RouteId = EntityId;
using FleetId = EntityId;

// A player of the galaxy: the owner of planets, fleets and (later) credits, tech and victory
// (ADR-020: players own, seats command). Faction and flags are the campaign data's; the galaxy
// gives them no meaning yet.
struct GalacticPlayer {
    PlayerId player_id{};
    FactionId faction_id{};
    std::uint32_t flags{};
    friend constexpr bool operator==(const GalacticPlayer&, const GalacticPlayer&) noexcept = default;
};

// A seat: one controller seated in exactly one player (ADR-020: seats command, players own).
// Every command is issued by a seat. Vanilla GC has one human seat per human player, coop GC two
// human seats in one player; every AI player and each script host get a seat of their own, so all
// input has the same shape. `active` is the tick-zero state; a seat leaving or rejoining is a
// session command (coop seats work). The human roster is at most eight seats on one coop side
// or up to galactic_max_human_sides versus sides, explicitly grouped independently of owning player/faction.
// AI/script players do not consume human seats or sides.
struct Seat {
    SeatId seat_id{};
    PlayerId player{};
    SeatKind kind{SeatKind::human};
    std::uint32_t lobby_slot{};
    bool active{true};
    HumanSideId human_side_id{}; // nonzero for humans; zero for system issuers (AI/script)
    friend constexpr bool operator==(const Seat&, const Seat&) noexcept = default;
};

// WGS-P01..P06: explicit session policy, independent of persistent ownership.
enum class FactionControl : std::uint8_t { human = 1, ai = 2, passive = 3 };
struct TeamLead {
    HumanSideId side{};
    SeatId lead{};
    bool observer_ai{}; // agreed filtered battle perspective
    friend bool operator==(const TeamLead&, const TeamLead&) = default;
};
struct FactionController {
    PlayerId player{};
    FactionControl kind{FactionControl::ai};
    FactionControl dropout{FactionControl::ai};
    std::vector<std::uint8_t> configuration, state;
    friend bool operator==(const FactionController&, const FactionController&) = default;
};
struct SeatControlSetup {
    std::vector<TeamLead> teams; // ascending side ID
    std::vector<FactionController> controllers; // every player, ascending player ID
    friend bool operator==(const SeatControlSetup&, const SeatControlSetup&) = default;
};
// Join choice of an uninvolved human seat (owner rules D11-D13, legacy #8082): a seat whose faction is not in the battle
// joins one of the two fighting sides before the battle starts, or stays on the galaxy (`stay_out`): a seat that stays out
// has no battle player (it commands nothing in the battle and keeps playing the galaxy). The wire value is the enum value
// (u8); `stay_out` only appears in games started after it was added. #9635: `spectate` is the opt-in to watch the battle
// read-only; an uninvolved seat starts on `stay_out` and switches between the two until the battle starts. `pending` only
// remains in rows of games saved before #9635 (they keep the deadline).
enum class BattleJoinSide : std::uint8_t { pending = 0, first = 1, second = 2, stay_out = 3, spectate = 4 };
// Owner decision O1 (12-01): a legacy `pending` seat that has not chosen when the countdown ends stays out (it is not put on a side). This is
// the one place the default lives; the session applies it at the deadline (GalacticSession::resolve_battle_roles) and tests
// exercise both values explicitly.
inline constexpr BattleJoinSide battle_join_deadline_default = BattleJoinSide::stay_out;
struct BattleJoin {
    SeatId seat{};
    BattleJoinSide side{BattleJoinSide::pending};
    friend constexpr bool operator==(const BattleJoin&, const BattleJoin&) noexcept = default;
};
// The conflict-scoped join state. `first_player` is the player team: the friendly side every seat that has not chosen
// joins when the deadline passes (the human fighting faction; with two human fighting factions the one whose human side
// has the lower id; with none, the invader). `deadline_tick` is a session tick, agreed by every peer. `joins` holds one
// row per active uninvolved human seat at the start of the conflict, ascending by seat; `resolved` is set when every
// active row is decided or the deadline has passed, and the battle starts only then.
// #8449: the all-peers-ready gate of a multiplayer child battle. One row per active human fighter in the
// conflict; a seat's viewer reports (BattleViewReady) when its battle scene is loaded. The child stays at tick zero until
// every active row is ready or `ready_deadline_tick` (a session tick, agreed by every peer) has passed.
struct BattleReady {
    SeatId seat{};
    bool ready{};
    friend constexpr bool operator==(const BattleReady&, const BattleReady&) noexcept = default;
};
struct BattleRoleChoice {
    EntityId conflict{};
    PlayerId first_player{}, second_player{};
    std::uint64_t started_tick{}, deadline_tick{};
    bool resolved{};
    std::vector<BattleJoin> joins;
    // The readiness gate (#8449): the roster is completed when join choices resolve.
    std::uint64_t ready_deadline_tick{};
    bool ready_resolved{true};
    std::vector<BattleReady> ready;
    friend bool operator==(const BattleRoleChoice&, const BattleRoleChoice&) = default;
};
struct SeatControlState {
    SeatControlSetup control;
    std::optional<BattleRoleChoice> battle;
    friend bool operator==(const SeatControlState&, const SeatControlState&) = default;
};
// WGS-P02/P04: proposed policy pending owner; bounded roster work, one replaceable function.
void update_seat_control_policy(SeatControlState& state, std::span<const Seat> seats);

// A planet at its galactic position, with its current owner. Target control, bases, slots,
// structures and the rest of WGS-49..52 join as their tickets land.
struct Planet {
    PlanetId id{};
    math::Vec3 position{};
    PlayerId owner{};
    friend constexpr bool operator==(const Planet&, const Planet&) noexcept = default;
};

// WGA-127/256: single authoritative access owner. A missing reveal override
// uses the live local observer's discovery record; story reveal writes are explicit.
struct PlanetAccess {
    PlanetId planet{};
    bool restricted{};
    std::optional<bool> local_revealed;
    bool invasion_disabled{}; // WST-42 ENABLE_INVASION: a human's own landing order on another player's planet is refused
    friend bool operator==(const PlanetAccess&, const PlanetAccess&) = default;
};
struct PlanetAccessState {
    std::uint64_t generation{1};
    std::vector<PlanetAccess> planets; // ascending planet identity, complete table
    friend bool operator==(const PlanetAccessState&, const PlanetAccessState&) = default;
};

// A trade route between two distinct planets (WGM-16 owns the graph rule).
struct Route {
    RouteId id{};
    PlanetId from{};
    PlanetId to{};
    math::Fixed hs_speed_factor{math::Fixed::from_raw(math::Fixed::scale)};
    friend constexpr bool operator==(const Route&, const Route&) noexcept = default;
};

// One fleet member: its persistent ID and object type.
struct FleetMember {
    EntityId id{};
    TypeId type{};
    bool pathfinder{}; // WGT-06/40: explicit player selection; never automatic
    friend constexpr bool operator==(const FleetMember&, const FleetMember&) noexcept = default;
};

// A fleet in orbit of a planet, with its members in their fleet order (WGS-53: ordered
// membership, never re-sorted). Paths, hops and speeds join with fleet locomotion.
struct FleetTransit {
    std::vector<PlanetId> path;
    std::uint32_t hop{}; // source index; desired planet is hop + 1
    math::Vec3 desired{}, velocity{};
    math::Fixed base_speed{}, speed{};
    std::vector<EntityId> packed;
    std::optional<std::uint8_t> destination_slot;
    SeatId producer{};
    std::uint64_t sequence{};
    math::Vec3 desired_facing{};
    EntityId destination_actor{}; // WGM-14/34: original supplied identity, resolved on final arrival
    friend bool operator==(const FleetTransit&, const FleetTransit&) = default;
};
struct FleetMotion {
    math::Vec3 position{}, facing{};
    std::optional<FleetTransit> transit;
    std::uint64_t orbit_entry{}; // runtime orbit-list order, retained while enroute
    bool land_on_arrival{}; // GGS-06: retained independently of a refused movement leg
    friend bool operator==(const FleetMotion&, const FleetMotion&) = default;
};
struct Fleet {
    FleetId id{};
    PlayerId owner{};
    PlanetId orbit{};
    std::vector<FleetMember> members;
    std::uint8_t orbit_slot{}; // WGM-15: logical 0/1/2, independent of travel
    FleetMotion motion{};
    std::optional<PlanetId> raid_destination{};
    std::uint32_t retreats{}; // WST-132: orbital retreats so far; one ends the story movement blocks begun before it
    friend bool operator==(const Fleet&, const Fleet&) = default;
};

// Existing live identities outside a fleet, awaiting attachment (production/setup seam).
// This is orbital presence; transport surface contents remain a separate owning lane.
struct DetachedUnit {
    FleetMember member;
    PlayerId owner{};
    PlanetId planet{};
    friend bool operator==(const DetachedUnit&, const DetachedUnit&) = default;
};
struct FleetTypeTraits {
    TypeId type{};
    bool transport{}, can_hyperspace_without_ability{}; // WGM-83, validated original types
    bool requires_live_children{}; // flat members cannot stand in for live container contents
    bool space_pathfinder{true}; // space representation or transport, supplied by the content provider
    friend bool operator==(const FleetTypeTraits&, const FleetTypeTraits&) = default;
};
// Typed replayable inputs for WGM-07's mode admission. Later speech/conflict services own
// changes to these inputs; this lane does not infer them from presentation state.
struct FleetManagementGates {
    bool queued_campaign_conflict{}, active_speech{};
    friend bool operator==(const FleetManagementGates&, const FleetManagementGates&) = default;
};
// WGM-07: retail refuses fleet management while the galaxy is paused. The project admits the listed
// command kinds during a player pause behind this typed, replayed policy (a deviation from retail).
// System holds (pending conflict, battle summary, child battle) and invasion from orbit never admit,
// whatever the policy says.
enum class PausedAdmission : std::uint8_t { refuse = 0, admit = 1 };
struct PausePolicy {
    PausedAdmission fleet_management{}; // create/merge/add/remove/transfer members, orbit slot
    PausedAdmission surface_deploy{}; // lift to orbit, land to surface
    PausedAdmission fleet_move{}; // orders to other systems: the transit is set now, locomotion waits for the resume
    [[nodiscard]] static constexpr PausePolicy admit_all() noexcept {
        return {PausedAdmission::admit, PausedAdmission::admit, PausedAdmission::admit};
    }
    friend bool operator==(const PausePolicy&, const PausePolicy&) = default;
};
struct FleetControlSetup {
    std::vector<DetachedUnit> detached_units; // ascending member ID
    std::vector<FleetTypeTraits> types; // ascending supplied TypeId
    FleetManagementGates gates;
    PausePolicy pause{}; // the sim default is retail (all refuse); the campaign builder chooses
    friend bool operator==(const FleetControlSetup&, const FleetControlSetup&) = default;
};

// Authored, replayable locomotion inputs. Eligibility and live children are supplied by
// the owning object/ability service, never inferred from an authored squadron template.
struct MovementType {
    TypeId type{};
    math::Fixed hyperspace_speed{}, build_cost{};
    std::uint32_t squadron_capacity{};
    bool hyperspace_eligible{}, squadron{}, fleet_container{}, skips_combat{};
    bool transport{}; // WGM-26/38: own travel speed, contained troops for combat skipping
    math::Fixed piracy_value{}; // WGM-150: original-type Piracy_Value_Credits of a leaf member
    math::Fixed cheap_bribe{}, expensive_bribe{}; // WGM-85: original-type Cheap/Expensive_Bribe_Cost of a leaf member
    friend bool operator==(const MovementType&, const MovementType&) = default;
};
struct MovementContents {
    EntityId container{};
    std::vector<FleetMember> children;
    friend bool operator==(const MovementContents&, const MovementContents&) = default;
};
struct MovementPlayer {
    PlayerId player{};
    math::Fixed hyperspace_factor{}, corruption_bonus{};
    bool benefits_from_corruption{};
    bool easily_bribed{}; // WGM-85: selects Cheap (set) or Expensive bribe cost when this player owns the destination
    friend bool operator==(const MovementPlayer&, const MovementPlayer&) = default;
};
struct MovementPlanet {
    PlanetId planet{};
    math::Fixed bounds_half_z{}; // WGM-28: model world bounds, not galaxy-art coordinates
    bool corrupted{};
    friend bool operator==(const MovementPlanet&, const MovementPlanet&) = default;
};
struct MovementAccess {
    PlayerId player{};
    PlanetId planet{};
    bool accessible{}, potential_conflict{}; // control/conflict-owner seams, WGM-31/32
    friend bool operator==(const MovementAccess&, const MovementAccess&) = default;
};
// WGM-37: immutable raid policy and resolved type categories from effective data.
struct RaidRules {
    FactionId required_faction{};
    std::uint32_t free_categories{}, limited_categories{}, max_heroes{}, max_limited{};
    friend bool operator==(const RaidRules&, const RaidRules&) = default;
};
struct RaidType {
    TypeId type{};
    std::uint32_t categories{};
    bool hero{}, stays_in_transport{};
    friend bool operator==(const RaidType&, const RaidType&) = default;
};
struct RaidSetup {
    RaidRules rules;
    std::vector<RaidType> types;
    friend bool operator==(const RaidSetup&, const RaidSetup&) = default;
};
struct MovementSetup {
    std::vector<MovementType> types;
    std::vector<MovementContents> contents;
    std::vector<MovementPlayer> players;
    std::vector<MovementPlanet> planets;
    std::vector<MovementAccess> access; // player, planet order; complete observer table
    math::Fixed mode_modifier{}; // explicit effective GC modifier, WGM-26; never a slider value
    std::optional<RaidSetup> raid{};
    friend bool operator==(const MovementSetup&, const MovementSetup&) = default;
};

// WGM-66: political owner, military controller and orbital occupant are separate.
struct ControlBase {
    PlayerId owner{};
    std::uint32_t level{};
    friend bool operator==(const ControlBase&, const ControlBase&) = default;
};
struct SurfaceForce {
    EntityId id{};
    TypeId type{};
    PlayerId owner{};
    friend bool operator==(const SurfaceForce&, const SurfaceForce&) = default;
};
struct ControlType {
    TypeId type{};
    std::uint8_t political_control{}; // Compact representation for binary authored values.
    bool stealth{}; // supplied by the live ability service
    bool ground_capable{}; // supplied capability predicate, WGM-U09
    // LSA-19: signed contributions are summed before the planet clamps to -1..1.
    std::optional<std::int64_t> signed_political_control{};
    friend bool operator==(const ControlType&, const ControlType&) = default;
};
// GPC-01: an ability instance is keyed by actor and its authored profile index.
struct ControlAbility {
    bool protection{}, enabled{true};
    std::uint32_t category{};
    math::Fixed multiplier{};
    friend bool operator==(const ControlAbility&, const ControlAbility&) = default;
};
struct ControlAbilityType {
    TypeId type{};
    std::vector<ControlAbility> abilities;
    friend bool operator==(const ControlAbilityType&, const ControlAbilityType&) = default;
};
struct ControlAbilitySource {
    PlanetId planet{};
    EntityId actor{};
    TypeId type{};
    std::uint32_t ability{}; // zero-based index in the current type's abilities
    PlayerId owner{};
    friend bool operator==(const ControlAbilitySource&, const ControlAbilitySource&) = default;
};
// WGM-106: current ordinary-object facts; capability depends on this object's
// direct live payload, so it cannot be cached once per shared carrier type.
struct GroundCapabilityType {
    TypeId type{};
    math::Fixed combat_power;
    bool transport{}, stays_in_transport{};
    friend bool operator==(const GroundCapabilityType&, const GroundCapabilityType&) = default;
};
struct ControlPlayer {
    PlayerId player{};
    bool neutral{}, playable{};
    FactionId faction{}; // leaning compares factions, not owning player identities
    bool tutorial{}; // WST-146: set by a story's TUTORIAL_PLAYER, never cleared
    friend bool operator==(const ControlPlayer&, const ControlPlayer&) = default;
};
struct ControlRelation {
    PlayerId player{}, other{};
    bool allied{};
    friend bool operator==(const ControlRelation&, const ControlRelation&) = default;
};
struct ControlCap {
    PlayerId player{};
    std::uint8_t maximum{}; // resolved faction-name cap, WGM-95; absent means 5
    friend bool operator==(const ControlCap&, const ControlCap&) = default;
};
struct ControlTransitionModifier {
    std::uint32_t category{};
    EntityId source{};
    math::Fixed multiplier{};
    std::uint64_t expires_frame{}; // zero means no expiry
    friend bool operator==(const ControlTransitionModifier&, const ControlTransitionModifier&) = default;
};
// WGT-84 / WGM-187: separate tactical records, never galactic production actors.
struct TacticalBuiltStructure {
    TypeId type{};
    math::Vec3 position{};
    std::uint32_t enable_level{}; // WGT-84 validates 0..5
    PlayerId owner{};
    // WGT-84: a record is found by its horizontal place. The height is not compared: a restored child stands lower than the
    // finished construction that made the record (WBP-18).
    [[nodiscard]] bool stands_at(const math::Vec3& place) const noexcept {
        return position.x == place.x && position.y == place.y;
    }
    friend bool operator==(const TacticalBuiltStructure&, const TacticalBuiltStructure&) = default;
};
struct GroundLayoutEntry {
    EntityId object{};
    std::uint32_t marker{};
    friend bool operator==(const GroundLayoutEntry&, const GroundLayoutEntry&) = default;
};
struct ControlPlanet {
    PlanetId planet{};
    TypeId type{}; // capture history is per original planet type, WGM-76
    bool surface_accessible{}, retains_residual{}, destroyed{};
    ControlBase ground_base{}, starbase{};
    std::vector<SurfaceForce> landed; // live surface-list order, WGM-66
    std::array<PlayerId, 2> production_owner{}; // ground then space, WGM-66
    PlayerId leaning_player{};
    math::Fixed leaning{};
    std::vector<math::Fixed> special_control; // ground then space; at most three, WGM-70
    std::vector<ControlCap> caps;
    std::vector<ControlTransitionModifier> transition_modifiers;
    math::Fixed capture_reward{};
    std::vector<TacticalBuiltStructure> built_structures; // retained build order, WGT-84
    std::vector<GroundLayoutEntry> ground_layout; // assigned markers, sorted by object identity
    bool income_ability_terminated{}; // WGEP-170: retained until a qualifying callback
    friend bool operator==(const ControlPlanet&, const ControlPlanet&) = default;
};
struct ControlRoute {
    RouteId route{};
    math::Fixed political_gain{};
    friend bool operator==(const ControlRoute&, const ControlRoute&) = default;
};
struct PlanetControl {
    PlanetId planet{};
    bool initialized{};
    PlayerId current_player{}, target_player{}, controller{}, orbital_player{};
    math::Fixed current{}, target{};
    bool contested{}, blockaded{};
    math::Fixed political_income{}; // WGEP-08/75 retained source; neutral/nonpositive does not remove it
    std::optional<math::Fixed> alignment_multiplier{}; // CGS-17: retained until a changed nondegrading target edits it
    friend bool operator==(const PlanetControl&, const PlanetControl&) = default;
};
struct CapturedPlanetType {
    PlayerId player{};
    TypeId type{};
    friend bool operator==(const CapturedPlanetType&, const CapturedPlanetType&) = default;
};
struct ControlAlignmentModifier {
    PlanetId planet{};
    PlayerId player{};
    math::Fixed multiplier{}; // CGS-16: raw 1 - strength*bonus or 1 + strength*penalty
    friend bool operator==(const ControlAlignmentModifier&, const ControlAlignmentModifier&) = default;
};
struct PoliticalControlSetup {
    math::Fixed change_seconds{}; // authored Political_Control_Change_Time_Seconds, WGM-73
    std::uint32_t max_ground_forces{}; // authored Max_Ground_Forces_On_Planet, WGM-39/60
    std::vector<ControlPlayer> players;
    std::vector<ControlRelation> relations; // complete ordered player/other table
    std::vector<ControlType> types;
    std::vector<ControlPlanet> planets;
    std::vector<ControlRoute> routes;
    std::vector<PlanetControl> state; // empty initializes at construction, WGM-C04
    std::vector<CapturedPlanetType> captured_types;
    std::vector<EntityId> absent_forces; // control roster deaths; full return reconciliation owns containers
    std::vector<GroundCapabilityType> ground_capability_types; // empty retains legacy supplied predicates
    std::vector<ControlAbilityType> ability_types; // current-type profiles, ascending type
    std::vector<ControlAbilitySource> ability_sources; // physical presence, ascending planet/actor/ability
    std::vector<ControlAlignmentModifier> alignment_modifiers; // sparse, ascending planet/player
    friend bool operator==(const PoliticalControlSetup&, const PoliticalControlSetup&) = default;
};
// Completed control commits; consumers own victory/story, economy, production,
// corruption and observer visibility. Effects carry no guessed subsystem defaults.
struct PoliticalControlEffect {
    PlanetId planet{};
    PlayerId old_owner{}, new_owner{};
    bool owner_changed{}, stop_production{}, refresh_visibility{};
    bool first_capture{};
    math::Fixed capture_reward{};
    friend bool operator==(const PoliticalControlEffect&, const PoliticalControlEffect&) = default;
};
// Ordinary FT-08 result input; the winner does not replace political ownership.
struct ControlBattleReturn {
    PlanetId planet{};
    PlayerId invader{}, defender{}, winner{};
    PlayerId station_owner{}; // space return: the owner whose starbase fought; zero means the defender
    // Space return: who gets the final blow on the planet, told with a lost star base and the structures it takes along (WAR-43a,
    // WGP-104). A played battle names the invader whatever its outcome. Only for the live scoring script; not journaled.
    PlayerId station_killer{};
    bool land{};
    std::uint32_t station_level{};
    // WAR-43: an auto-resolve space return that destroys the losing planet's base also clears the planet's space special
    // structures. A real battle return leaves them (WGM-57: only structures that died in the fight leave).
    bool clear_space_structures{};
    // WGP-98 / WAR-43a: who destroyed the station in this space battle; zero when nobody did (it stands, or its owner gave it up). For the
    // campaign score ledger; `station_killer` above names the invader also when the owner took the station along.
    PlayerId station_destroyer{};
    // WGM-62: land return: who leaves the surface after this return. Conquest keeps that player's living landed transports for the
    // departure (apply_retreat_return); zero means that nobody does.
    PlayerId surface_retreat{};
    std::vector<EntityId> destroyed;
    std::vector<SurfaceForce> surviving_invaders;
};
// Galactic time (ADR-013): one galactic tick is one FoC logical frame, 1/30 s.
inline constexpr std::uint32_t galactic_frames_per_second = 30;
// WGM-04: the periodic checks run on every galactic frame divisible by 30; a code constant.
inline constexpr std::uint64_t periodic_check_frames = 30;

// The galaxy's rule constants, converted from the campaign's content at load (data-driven, never
// a literal in the simulation). `fiscal_cycle_frames` is `Fiscal_Cycle_Time_In_Secs` in logical
// frames (WGM-02, WGEP-02; fiscal_cycle_frames() below); zero means the galaxy has no fiscal window.
struct GalacticRules {
    std::uint32_t fiscal_cycle_frames{};
    // Opt-in graph rules; absent in the legacy synthetic corpus. WGM-16, authored constant.
    std::optional<math::Fixed> maximum_fleet_movement_distance{};
    friend constexpr bool operator==(const GalacticRules&, const GalacticRules&) noexcept = default;
};

// WGS-11..13/39: represented player startup economy. Future fiscal/production services own
// changes to these balances; campaign entry alone assigns the initial values.
struct GalacticPlayerEconomy {
    PlayerId player{};
    math::Fixed credits;
    math::Fixed credit_cap;
    std::int64_t current_tech{};
    std::int64_t maximum_tech{};
    friend bool operator==(const GalacticPlayerEconomy&, const GalacticPlayerEconomy&) = default;
};
struct PlayerEconomySetup {
    std::vector<GalacticPlayerEconomy> players; // exactly one row per listed player, in player order
    friend bool operator==(const PlayerEconomySetup&, const PlayerEconomySetup&) = default;
};

// Fiscal eligibility and positive-addition factor are explicit, sourced
// inputs (WGEP-03/16); human callers supply one, AI callers supply difficulty data.
// Corruption and the black-market multiplier writer remain separate seams.
struct FiscalPlayer {
    PlayerId player{};
    bool earns_planet_income{};
    math::Fixed positive_credit_multiplier;
    friend bool operator==(const FiscalPlayer&, const FiscalPlayer&) = default;
};
struct PlanetBaseIncome {
    PlanetId planet{};
    math::Fixed credits;
    friend bool operator==(const PlanetBaseIncome&, const PlanetBaseIncome&) = default;
};
// WGEP-06..09/63/75: immutable authored inputs, separate from live ownership.
// `invalid` is a planet type that authors no alignment (the unset default, never a faction value).
enum class IncomeAlignment : std::uint8_t { neutral, light, dark, invalid };
struct IncomeCurvePoint {
    math::Fixed x, y;
    friend bool operator==(const IncomeCurvePoint&, const IncomeCurvePoint&) = default;
};
struct IncomeFaction {
    PlayerId player{};
    IncomeAlignment alignment{};
    friend bool operator==(const IncomeFaction&, const IncomeFaction&) = default;
};
struct IncomePlanet {
    PlanetId planet{};
    IncomeAlignment alignment{};
    math::Fixed strength{};
    friend bool operator==(const IncomePlanet&, const IncomePlanet&) = default;
};
struct IncomeRoute {
    RouteId route{};
    math::Fixed factor{};
    friend bool operator==(const IncomeRoute&, const IncomeRoute&) = default;
};
struct PlanetIncomeRules {
    math::Fixed maximum_alignment_bonus, maximum_alignment_penalty;
    std::vector<IncomeCurvePoint> political_curve;
    std::vector<IncomeFaction> factions;
    std::vector<IncomePlanet> planets;
    std::vector<IncomeRoute> routes;
    friend bool operator==(const PlanetIncomeRules&, const PlanetIncomeRules&) = default;
};
struct FiscalSetup {
    math::Fixed credit_cap_per_planet;
    std::vector<FiscalPlayer> players; // exactly in setup player order
    std::vector<PlanetBaseIncome> planets; // exactly in setup planet order
    std::optional<PlanetIncomeRules> contributions{}; // optional tail of GC fiscal tag 6
    friend bool operator==(const FiscalSetup&, const FiscalSetup&) = default;
};

enum class ProductionDomain : std::uint8_t { ground = 0, space = 1 };
enum class ProductionKind : std::uint8_t { unit = 0, structure = 1, starbase = 2, technology = 3 };
// Location-adjusted, validated content inputs (WGEP-18..34). Modifier/corruption
// producers own price/time preparation; queues retain these values at admission.
struct ProductionOffer {
    TypeId type{};
    ProductionDomain domain{};
    ProductionKind kind{};
    math::Fixed price, seconds, population;
    std::int64_t tech{}, required_ground_level{}, required_space_level{}, base_level{}, target_tech{};
    std::int64_t planet_limit{-1}, current_limit{-1}, lifetime_limit{-1};
    bool affiliated{}, cinematic{}, initially_locked{}, initially_placed{}, requires_initial_placement{};
    // Named producer/prerequisite seams; unknown content is never admitted by default.
    bool direct_build_allowed{}, surface_exception{}, slicer_unlockable{};
    std::vector<std::vector<TypeId>> required_structures; // AND of OR groups, WGEP-21
    std::vector<TypeId> required_orbiting_units;
    // GHUD-S57: the type's authored Build_Cost_Credits before every multiplier; presentation compares `price` with it.
    math::Fixed authored_price;
    bool sellable{true}; // GHUD-S84: effective authored permission, including hero/superweapon defaults.
    friend bool operator==(const ProductionOffer&, const ProductionOffer&) = default;
};
struct ProductionEntry {
    TypeId type{};
    PlayerId builder{};
    EntityId build_id{};
    math::Fixed price, full_seconds, last_remaining;
    std::uint64_t start_frame{}, duration_frames{};
    bool pay_as_you_go{};
    friend bool operator==(const ProductionEntry&, const ProductionEntry&) = default;
};
struct ProductionObject {
    EntityId id{};
    TypeId type{};
    PlayerId owner{};
    math::Fixed paid_cost;
    ProductionDomain domain{};
    ProductionKind kind{};
    friend bool operator==(const ProductionObject&, const ProductionObject&) = default;
};
struct PlanetProduction {
    PlanetId planet{};
    PlayerId target_owner{}, starbase_owner{}, ground_occupier{}, orbit_occupier{};
    TypeId starbase_type{};
    std::int64_t ground_level{}, space_level{}, maximum_space_level{}, ground_slots{}, space_slots{};
    std::int64_t landed_transports{}, maximum_ground_forces{};
    // Legacy setup-only gate; live WGEP-24/38 checks use fleet_blockers when supplied.
    bool enabled{}, surface_accessible{}, starbase_blocked{};
    SharedRows<ProductionOffer> offers; // ascending type ID; planet restrictions already filtered; shared between publications
    std::array<std::vector<ProductionEntry>, 2> queues;
    std::vector<ProductionObject> objects; // ground units/structures; orbital structures
    friend bool operator==(const PlanetProduction&, const PlanetProduction&) = default;
};
struct ProductionCount {
    TypeId type{};
    std::uint64_t owned{}, historical{};
    friend bool operator==(const ProductionCount&, const ProductionCount&) = default;
};
struct ProductionPlayer {
    PlayerId player{};
    bool human{}, pay_as_you_go{}, uses_population_cap{};
    math::Fixed population_capacity, population_used;
    // Census seam: supplied owned/history counts exclude this setup's queues.
    std::vector<ProductionCount> counts;
    std::vector<TypeId> locked, unlocked;
    // WST-40 DISABLE_BUILDABLE: a list of its own. A listed type shows greyed for a human, the AI never picks it, and entries
    // already queued run on; ENABLE_BUILDABLE takes it off again. A lock or unlock does not touch it.
    std::vector<TypeId> disabled;
    friend bool operator==(const ProductionPlayer&, const ProductionPlayer&) = default;
};
// A space conflict raised outside the step, waiting for the next step: `invader` starts it, whichever fleet raised it.
struct CarriedConflict {
    PlanetId planet{};
    PlayerId invader{};
    friend bool operator==(const CarriedConflict&, const CarriedConflict&) = default;
};
// When the last battle at a planet ended and when it last changed owner (GGL-02, WGA-513, WGA-518), as completed session
// ticks. Absent: it has not happened in this campaign. The initial ownership is not a change.
struct PlanetEventFrames {
    PlanetId planet{};
    std::optional<std::uint64_t> space_conflict_end, ground_conflict_end, owner_change;
    friend bool operator==(const PlanetEventFrames&, const PlanetEventFrames&) = default;
};
// WGA-517: when the player's last conflict of each layer and side began.
struct PlayerConflictFrames {
    PlayerId player{};
    std::optional<std::uint64_t> space_defender, space_attacker, ground_defender, ground_attacker;
    friend bool operator==(const PlayerConflictFrames&, const PlayerConflictFrames&) = default;
};
struct CampaignEventFrames {
    std::vector<PlanetEventFrames> planets; // ascending planet, only planets with an event
    std::vector<PlayerConflictFrames> players; // ascending player, only players with a conflict
    friend bool operator==(const CampaignEventFrames&, const CampaignEventFrames&) = default;
};
// WGEP-24/38: explicit owning-service declarations, not inferred from diplomacy
// or member templates. Orbit and owner are read from the live fleet identity.
struct FleetProductionBlocker {
    FleetId fleet{};
    bool pending_deletion{}, skips_space_combat{}, cancels_starbase_production{};
    friend bool operator==(const FleetProductionBlocker&, const FleetProductionBlocker&) = default;
};
// WGS-80 / CGS-03: resolved authored inputs for the shared nested allocator.
// Member order and repetition are significant; these inputs survive reconstruction.
enum class NestedCreationRole : std::uint8_t { other, transport, company, squadron };
// WGM-161..163/169: qualified runtime dispatch and scalar ability owner.
enum class ActorCombatRole : std::uint8_t { unavailable, ordinary, fleet, transport, squadron };
struct ActorAbilityState {
    bool present{}, combat_skip{}, self_target{};
    math::Fixed evade_chance;
    friend bool operator==(const ActorAbilityState&, const ActorAbilityState&) = default;
};
struct NestedCreationType {
    TypeId type{}, transport{};
    NestedCreationRole role{};
    std::vector<TypeId> members;
    bool skips_combat{}, always_spawn_in_orbit{};
    ActorCombatRole combat_role{ActorCombatRole::unavailable};
    ActorAbilityState abilities;
    friend bool operator==(const NestedCreationType&, const NestedCreationType&) = default;
};
struct NestedCreationRelation {
    PlayerId player{}, other{};
    bool enemy{};
    friend bool operator==(const NestedCreationRelation&, const NestedCreationRelation&) = default;
};
struct NestedCreationSetup {
    TypeId fleet_type{};
    std::vector<NestedCreationType> types;
    std::vector<NestedCreationRelation> relations;
    TypeId squadron_type{}; // CRP-01: validated current container, distinct from represented template
    friend bool operator==(const NestedCreationSetup&, const NestedCreationSetup&) = default;
};
// WGEP-147: complete registered types, independent of producer offers or price.
struct TechnologyType {
    TypeId type{};
    std::int64_t tech{};
    bool initially_locked{}, slicer_unlockable{};
    std::vector<PlayerId> affiliated_players; // ascending player ID
    friend bool operator==(const TechnologyType&, const TechnologyType&) = default;
};
struct ProductionSetup {
    std::uint32_t maximum_human_queue{}; // Max_Build_Queue, WGEP-27
    std::vector<ProductionPlayer> players;
    std::vector<PlanetProduction> planets;
    // Absent retains legacy setup flags; present (including empty) selects live checks.
    std::optional<std::vector<FleetProductionBlocker>> fleet_blockers{};
    std::optional<NestedCreationSetup> nested_creation{};
    std::vector<TechnologyType> technology_types{}; // ascending type ID, complete registry
    friend bool operator==(const ProductionSetup&, const ProductionSetup&) = default;
};

// Original strategic types and owned-list metadata (WGEP-48/49/62).
// Existing planet/member/result IDs may carry an override; other rows represent
// owned containers or transports absent from the fleet/result tables.
struct HistoryType {
    math::Fixed power; // resolved galactic AI_Combat_Power, WGP-191
    bool fleet{}, transport{}, squadron{};
    friend bool operator==(const HistoryType&, const HistoryType&) = default;
};
struct CensusType {
    TypeId type{};
    math::Fixed population;
    std::int64_t additional_capacity{};
    // WGEP-78: sorted unique company members/transport and squadron members.
    std::vector<TypeId> members{};
    bool company{}; // WGS-80: original dummy company on its live transport
    TypeId transport{}; // exact authored runtime transport binding, not any member
    // GHUD-S93: current representation, contents and original-type permission differ.
    math::Fixed authored_price{};
    std::uint8_t sale_policy{}; // 0 default, 1 always, 2 never
    bool named_hero{}, superweapon{};
    std::optional<HistoryType> history{};
    friend bool operator==(const CensusType&, const CensusType&) = default;
};
struct CensusObject {
    EntityId id{};
    TypeId original_type{};
    PlayerId owner{};
    PlanetId planet{};
    EntityId container{}; // immediate container only, never the whole ancestor chain
    bool dead{}, delete_pending{};
    TypeId current_type{}; // zero is an unavailable representation, never original-type fallback
    EntityId generated_source{}; // CRP-02: actual source actor; zero for ordinary construction
    ActorCombatRole combat_role{ActorCombatRole::unavailable};
    ActorAbilityState abilities{};
    std::optional<bool> garrison{}; // GAG-01..03: retained owner fact, absence refuses
    math::Fixed paid_cost{}; // GHUD-S94: actual cost survives nested placement and save/restore.
    std::optional<bool> story_prevent_ai_usage{}, story_prefer_ground{}; // World-owned script writes; absent until written.
    friend bool operator==(const CensusObject&, const CensusObject&) = default;
};
struct CensusPlayer {
    PlayerId player{};
    std::int64_t base_capacity{};
    bool ai_uses_cap{}; // WGEP-62: omitted XML defaults false
    std::vector<PlanetId> unusable_planets;
    friend bool operator==(const CensusPlayer&, const CensusPlayer&) = default;
};
struct PopulationCensus {
    std::vector<CensusType> types; // ascending original type ID
    std::vector<CensusPlayer> players; // setup player order
    std::vector<CensusObject> objects; // ascending ID
    friend bool operator==(const PopulationCensus&, const PopulationCensus&) = default;
};
struct PopulationTotal {
    PlayerId player{};
    math::Fixed capacity, used, reserved;
    bool uses_cap{};
    friend bool operator==(const PopulationTotal&, const PopulationTotal&) = default;
};

// WGEP-16: positive additions use the supplied factor; debits do not. Clamp after
// adjustment. Arithmetic overflow is a diagnostic, never a wrapped account.
[[nodiscard]] core::Result<math::Fixed> adjusted_credits(math::Fixed balance,
    math::Fixed delta, math::Fixed positive_multiplier, math::Fixed cap);

// WGEP-02: seconds to logical frames, nearest integer with half ties away from zero. Refuses a
// duration that is not positive or does not fit.
[[nodiscard]] core::Result<std::uint32_t> fiscal_cycle_frames(math::Fixed seconds);

// The tick-zero galaxy. Players in strictly increasing nonzero ID; seats in strictly increasing
// nonzero ID, each seated in a listed player with a known kind; planets, routes and fleets
// each in strictly increasing ID; every planet, route, fleet and member ID nonzero and distinct
// from every other. Owners are listed players, route ends and orbits listed planets, and a
// fleet has at least one member. `debug_commands` admits the debug commands (tests and tools
// only; a campaign never sets it).
// Trusted campaign-return inputs, separate from player commands. Payloads belong
// to the campaign outcome owner; the galaxy journals successful boundary commits.
struct OutcomeJournalEntry {
    std::uint64_t completed_tick{};
    EntityId conflict{};
    std::vector<std::uint8_t> payload;
    friend bool operator==(const OutcomeJournalEntry&, const OutcomeJournalEntry&) = default;
};
enum class VictoryKind : std::uint8_t {
    all_planets = 1, no_enemy_planets, credits, control_fraction,
    homeworld_and_leader, kill_leader, named_planets, cycles,
    destroy_superweapon, superweapon_last_planet, superweapon_kill_leader,
    story_forced // WGS-173: distinct from authored ordinary galactic conditions
};
struct VictoryParameters {
    std::int64_t credits{}, cycles{};
    math::Fixed control_fraction{math::Fixed::from_raw(math::Fixed::scale)}; // WGS-78
    std::vector<std::string> factions, leaders, planets;
    friend bool operator==(const VictoryParameters&, const VictoryParameters&) = default;
};
struct GalacticVictoryCondition {
    VictoryKind kind{VictoryKind::all_planets};
    PlayerId player{};
    std::uint32_t delay{30}; // WGS-15..17
    VictoryParameters parameters;
    bool occurred{}, suppress_text{};
    friend bool operator==(const GalacticVictoryCondition&, const GalacticVictoryCondition&) = default;
};
struct VictoryTest {
    VictoryKind kind{VictoryKind::all_planets};
    PlayerId player{};
    friend bool operator==(const VictoryTest&, const VictoryTest&) = default;
};
// Copied provider values keep political, hero and return ownership in their subsystems.
struct VictoryPlayer {
    PlayerId player{};
    std::string faction;
    bool neutral{}, playable{}, human{}, ai{};
    math::Fixed credits{};
    PlayerId primary_enemy{};
    TypeId home{}, leader_company{};
    std::string leader_unit{}; // first authored ground unit of the leader company, WGS-24
    std::string planet_leader_unit{}; // direct faction leader type for landed destruction, WGS-79
    TypeId leader_unit_type{}, planet_leader_type{}; // exact authored bindings, never company/member guesses
    friend bool operator==(const VictoryPlayer&, const VictoryPlayer&) = default;

};
struct VictoryPlanet {
    PlanetId planet{};
    TypeId type{};
    PlayerId current{}, target{}, owner{};
    bool destroyed{};
    friend bool operator==(const VictoryPlanet&, const VictoryPlanet&) = default;

};
struct VictoryLeader {
    PlayerId owner{};
    TypeId company{};
    std::string unit;
    bool scheduled_return{}, dead{}, marked_for_death{}, deletion_pending{};
    PlayerId killer{};
    EntityId object{}; // qualified active unit or defeated return identity
    friend bool operator==(const VictoryLeader&, const VictoryLeader&) = default;

};
struct VictoryType {
    std::string name;
    TypeId type{};
    friend bool operator==(const VictoryType&, const VictoryType&) = default;
};
struct VictoryContext {
    bool multiplayer{}, tutorial_delayed{};
    std::uint64_t fiscal_cycle{};
    std::vector<VictoryPlayer> players;
    std::vector<VictoryPlanet> planets;
    std::vector<ControlRelation> relations;
    std::vector<VictoryType> types;
    std::vector<TypeId> superweapon_killers; // resolved original-type traits
    std::vector<VictoryLeader> leaders; // scheduled returns then active-mode object order
    friend bool operator==(const VictoryContext&, const VictoryContext&) = default;

};

struct VictoryState {
    VictoryContext context; // pinned metadata; live politics/credits are gathered by the session
    std::vector<GalacticVictoryCondition> installed;
    std::optional<GalacticVictoryCondition> pending;
    std::int64_t remaining{};
    std::uint64_t last_service{};
    std::uint32_t waits{};
    bool use_retry{}, retry_waiting{}, result_dispatched{};
    std::vector<VictoryTest> queued;
    friend bool operator==(const VictoryState&, const VictoryState&) = default;
};
// WGEP-10/11/31/54: authored source profiles, independent of tactical streams.
struct PlanetIncomeAbility {
    math::Fixed percentage, absolute, colony_multiplier;
    friend bool operator==(const PlanetIncomeAbility&, const PlanetIncomeAbility&) = default;
};
struct GamblingIncomeAbility {
    math::Fixed chance, minimum, maximum;
    std::uint32_t interval_frames{};
    friend bool operator==(const GamblingIncomeAbility&, const GamblingIncomeAbility&) = default;
};
struct EconomicReduction {
    TypeId type{};
    std::uint32_t category{};
    math::Fixed reduction;
    bool price{}, galaxy_wide{};
    // WGEP-73/74: absent for planet/explicit primitive profiles; otherwise select the live source owner.
    std::optional<PlayerId> source_owner{};
    friend bool operator==(const EconomicReduction&, const EconomicReduction&) = default;
};
// WGEP-163: authored credit-halt sabotage profile. The duration is the authored
// seconds value; the live writer converts it once and retains the frames.
struct CreditHaltAbility {
    math::Fixed seconds;
    friend bool operator==(const CreditHaltAbility&, const CreditHaltAbility&) = default;
};
// WGEP-168: a type can author several Planet_Income_Bonus_Ability blocks; each is its own income source and the sources sum.
// `ability` is the block's authored position among the type's blocks (after same-name replacement); a block that starts disabled
// leaves a gap, so the position still names the block's own Specific_Mod_Source_Text row.
struct EconomicMining {
    std::uint32_t ability{};
    PlanetIncomeAbility profile;
    friend bool operator==(const EconomicMining&, const EconomicMining&) = default;
};
struct EconomicType {
    TypeId type{};
    std::optional<PlanetIncomeAbility> mining;    // the first enabled block, at position `mining_ability`
    std::uint32_t mining_ability{};
    std::vector<EconomicMining> more_mining;      // the later enabled blocks, in authored order
    std::optional<GamblingIncomeAbility> gambling;
    std::vector<EconomicReduction> reductions;
    std::optional<CreditHaltAbility> credit_halt;
    std::optional<math::Fixed> technology_price_reduction; // WGEP-166..168; planet-scoped source
    friend bool operator==(const EconomicType&, const EconomicType&) = default;
};
// Calls `visit(position, profile)` for each of the type's enabled mining blocks in authored order.
template <class Visit> void for_each_mining(const EconomicType& type, Visit&& visit) {
    if (type.mining) visit(type.mining_ability, *type.mining);
    for (const auto& row : type.more_mining) visit(row.ability, row.profile);
}
struct EconomicPlanet {
    PlanetId planet{};
    bool mining_colony{}, destroyed{}, intimidation{};
    friend bool operator==(const EconomicPlanet&, const EconomicPlanet&) = default;
};
struct EconomicSource {
    EntityId id{};
    TypeId type{};
    PlanetId planet{};
    PlayerId owner{};
    bool planet_source{}, enabled{true};
    friend bool operator==(const EconomicSource&, const EconomicSource&) = default;
};
struct IncomeSetup {
    SharedRows<EconomicType> types; // ascending original type; shared between copies (every publication copies the income state)
    std::vector<EconomicPlanet> planets; // complete, ascending planet
    // Declared nonplanet identities must be supplied by an owning lifecycle producer.
    // Missing movement/destruction callbacks remain GFS-U05, never guessed polling.
    std::vector<EconomicSource> sources; // ascending stable identity
    struct OfferBasis {
        PlanetId planet{};
        TypeId type{};
        math::Fixed price, seconds; // WGEP-29/32: before reduction and price rounding
        friend bool operator==(const OfferBasis&, const OfferBasis&) = default;
    };
    SharedRows<OfferBasis> offers; // ascending (planet, type), required for modifier admission; shared between copies
    friend bool operator==(const IncomeSetup&, const IncomeSetup&) = default;
};
struct GamblingIncomeState {
    EntityId source{};
    PlanetId planet{};
    std::uint64_t deadline{std::numeric_limits<std::uint32_t>::max()};
    math::Fixed income;
    bool scheduled{};
    PlayerId planet_owner{}; // previous target owner for WGEP-77 cleanup
    friend bool operator==(const GamblingIncomeState&, const GamblingIncomeState&) = default;
};
// WGEP-05/163/164: one unexpired Boolean income-blocking modifier. Actual planetary
// income is the logical OR of the rows of its planet; orbital blockade, AI
// hypothetical income and political ownership are separate inputs.
struct IncomeBlocker {
    PlanetId planet{};
    EntityId source{}; // unique ability source, never the planet owner
    std::uint64_t first_frame{}; // GC frame at which the source registered true
    std::uint64_t first_expired_frame{}; // first GC frame at which it no longer holds
    friend bool operator==(const IncomeBlocker&, const IncomeBlocker&) = default;
};
// WGEP-176: source identity is retained independently of its current value.
struct IncomeModifierIdentity {
    PlanetId planet{};
    EntityId source{};
    std::uint8_t kind{};
    friend bool operator==(const IncomeModifierIdentity&, const IncomeModifierIdentity&) = default;
};

// WGEP-10: an income source starts on whatever planet its object is at; an ownership
// change there ends it for the old owner's objects. The row lasts while the object stays.
struct IncomeWithdrawal {
    PlanetId planet{};
    EntityId source{};
    friend bool operator==(const IncomeWithdrawal&, const IncomeWithdrawal&) = default;
};
struct IncomeState {
    IncomeSetup inputs;
    std::vector<GamblingIncomeState> gambling; // stable source order
    std::uint64_t random_draws{};
    std::vector<IncomeBlocker> blockers; // ascending (planet, source); only unexpired rows
    std::vector<IncomeWithdrawal> withdrawn; // ascending (planet, source); WGEP-10
    std::vector<IncomeModifierIdentity> modifier_order; // ascending planet, insertion order within each planet
    friend bool operator==(const IncomeState&, const IncomeState&) = default;
};

// WGEP-04/12..14/29/32/55/58/80/81. Authored inputs and retained live facts.
// Corruption transition, actor lifecycle and ability callbacks are owning-host seams.
struct TechnologyPriceModifier {
    EntityId source{};
    math::Fixed additive;
    // Owning provider supplies the first expired GC frame, not a guessed duration.
    std::optional<std::uint64_t> first_expired_frame;
    friend bool operator==(const TechnologyPriceModifier&, const TechnologyPriceModifier&) = default;
};
struct CorruptionEconomyPlayer {
    PlayerId player{};
    std::uint32_t faction{};
    bool benefits{}, playable{}, human{};
    std::array<math::Fixed, 2> price{corruption_fixture::one, corruption_fixture::one};
    std::array<math::Fixed, 2> time{corruption_fixture::one, corruption_fixture::one};
    math::Fixed tech_purchase_multiplier{corruption_fixture::one};
    std::vector<TechnologyPriceModifier> technology_price_modifiers; // ascending source; WGEP-30/110
    std::int64_t displayed_tech_adjustment{}; // WGEP-99: add to current internal GC tech, no clamp
    std::set<std::uint32_t> unlocks;
    friend bool operator==(const CorruptionEconomyPlayer&, const CorruptionEconomyPlayer&) = default;
};
struct CorruptionEconomyPlanet {
    PlanetId planet{};
    corruption_fixture::Type corruption{};
    bool influenced{}, destroyed{};
    math::Fixed factor{corruption_fixture::one}, piracy{}, market_modifier{};
    corruption_fixture::Siphon siphon{};
    friend bool operator==(const CorruptionEconomyPlanet&, const CorruptionEconomyPlanet&) = default;
};
struct BlackMarketBuyer {
    EntityId buyer{};
    PlayerId owner{};
    bool present{true}, opposing_planet{}, causes_despawn{};
    math::Fixed price_modifier{corruption_fixture::one};
    std::vector<math::Fixed> absence_min, absence_max;
    // WGCH-70: committed handoff to the owning hero absence/destruction route.
    bool despawn_requested{};
    math::Fixed prepared_absence;
    friend bool operator==(const BlackMarketBuyer&, const BlackMarketBuyer&) = default;
};
struct BlackMarketMenu {
    EntityId buyer{};
    PlanetId planet{};
    std::vector<corruption_fixture::Offer> offers;
    math::Fixed absence;
    bool active{};
    friend bool operator==(const BlackMarketMenu&, const BlackMarketMenu&) = default;
};
struct EconomyCorruptionState {
    std::array<math::Fixed, 9> income_factors{}; // none + authored order
    math::Fixed factor_min, factor_max;
    bool tutorial{}, multiplayer{};
    std::vector<CorruptionEconomyPlayer> players;
    std::vector<CorruptionEconomyPlanet> planets;
    std::vector<corruption_fixture::MarketItem> items; // authored order, not sorted
    std::vector<BlackMarketBuyer> buyers; // stable identity order
    std::vector<BlackMarketMenu> menus; // stable buyer order
    std::uint64_t random_draws{}; // dedicated synchronized stream position
    friend bool operator==(const EconomyCorruptionState&, const EconomyCorruptionState&) = default;
};

// GFS-C-01/WGCH-70: live content is immutable; actors remain in the canonical census.
enum class AbilityKind : std::uint8_t { black_market = 1, technology_theft = 2, corruption = 3,
    superweapon_hack = 4, planet_destruction = 5, structure_sabotage = 6, hero_neutralization = 7, system_spy = 8,
    remove_corruption = 9, credit_siphon = 10 };
struct CorruptionChoice {
    corruption_fixture::Type type{}, required_mission_type{};
    math::Fixed price, credit_reward, unlock_build_cost;
    std::uint32_t unit_count{}, mission_count{};
    std::vector<TypeId> unit_types, planet_types;
    std::string briefing, map, script;
    std::uint8_t mode{}; // 0 none, 1 land, 2 space
    TypeId tactical_upgrade{}, build_unlock{};
    friend bool operator==(const CorruptionChoice&, const CorruptionChoice&) = default;
};
struct CorruptionAbilityProfile {
    std::string name;
    bool initially_enabled{true};
    friend bool operator==(const CorruptionAbilityProfile&, const CorruptionAbilityProfile&) = default;
};
// WGCH-18/19/189: validated authored removal controls, separate from corruption creation.
struct RemovalAbilityProfile {
    std::string name, text_identity, activation_sfx;
    math::Fixed cost_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed seconds{math::Fixed::from_raw(10 * math::Fixed::scale)};
    bool initially_enabled{true}, causes_despawn{}, hero{};
    friend bool operator==(const RemovalAbilityProfile&, const RemovalAbilityProfile&) = default;
};
// WGCH-39/40/103..107: authored credit siphon. The sampled percentage lies in [minimum, maximum] and the siphon runs for
// `cycles` fiscal cycles from deployment.
struct SiphonAbilityProfile {
    std::string name, text_identity;
    math::Fixed minimum, maximum;
    // WGCH-70/40: the authored absence (seconds) the consumed bearer's respawn is scheduled with is drawn between the
    // two; a result of zero or less, as of an unauthored pair, selects the default hero absence.
    math::Fixed respawn_minimum, respawn_maximum;
    std::uint32_t cycles{};
    bool initially_enabled{true}, causes_despawn{}, hero{};
    friend bool operator==(const SiphonAbilityProfile&, const SiphonAbilityProfile&) = default;
};
// WGCH-57/139: a named activated hack ability; names route through the authored activated list.
struct HackAbilityProfile {
    std::string name;
    bool initially_enabled{true};
    friend bool operator==(const HackAbilityProfile&, const HackAbilityProfile&) = default;
};
// WGCH-137/157: a named activated destruction ability; the authored activation style still selects the group.
struct DestructionAbilityProfile {
    std::string name;
    bool initially_enabled{true};
    friend bool operator==(const DestructionAbilityProfile&, const DestructionAbilityProfile&) = default;
};
struct CorruptionPlanet {
    PlanetId planet{};
    TypeId type{};
    bool retains_influence{};
    std::array<CorruptionChoice, 3> slots;
    math::Fixed removal_base_cost{};
    friend bool operator==(const CorruptionPlanet&, const CorruptionPlanet&) = default;
};
struct CorruptionPlayer {
    PlayerId player{};
    std::array<TypeId, 9> automatic_upgrades{};
    friend bool operator==(const CorruptionPlayer&, const CorruptionPlayer&) = default;
};
struct CorruptionPrerequisiteType {
    TypeId type{};
    bool consumable{}, named{};
    friend bool operator==(const CorruptionPrerequisiteType&, const CorruptionPrerequisiteType&) = default;
};
struct InitialCorruption {
    PlanetId planet{};
    corruption_fixture::Type type{};
    PlayerId recipient{};
    friend bool operator==(const InitialCorruption&, const InitialCorruption&) = default;
};
struct PreparedCorruption {
    corruption_fixture::Type type{};
    std::uint8_t slot{};
    friend bool operator==(const PreparedCorruption&, const PreparedCorruption&) = default;
};
enum class CorruptionPlanetFlag : std::uint8_t { restricted, hologram, black_market_restricted };
struct LiveCorruptionTransition {
    PlanetId planet{};
    corruption_fixture::Transition transition;
    bool restricted{}, hologram_enabled{}; // WGCH-200/201: per-planet story policy
    bool black_market_restricted{};        // WGEP-139: RESTRICT_BLACK_MARKET
    friend bool operator==(const LiveCorruptionTransition&, const LiveCorruptionTransition&) = default;
};
enum class CorruptionMissionState : std::uint8_t { queued, succeeded, failed, cancelled };
enum class CorruptionCompletionPhase : std::uint8_t { state_committed, automatic_upgrades, rewards };
struct LiveCorruptionMission {
    std::uint64_t request{};
    EntityId actor{};
    PlanetId planet{};
    PlayerId player{};
    PreparedCorruption choice;
    CorruptionMissionState state{};
    friend bool operator==(const LiveCorruptionMission&, const LiveCorruptionMission&) = default;
};
struct CorruptionUsage {
    PlayerId player{};
    std::array<std::uint32_t, 9> uses{};
    friend bool operator==(const CorruptionUsage&, const CorruptionUsage&) = default;
};
struct PlanetAbilityEntitlements {
    PlanetId planet{};
    PlayerId player{};
    std::vector<TypeId> automatic_upgrades, tactical_upgrades, build_unlocks;
    friend bool operator==(const PlanetAbilityEntitlements&, const PlanetAbilityEntitlements&) = default;
};
using AbilityCurvePoint = IncomeCurvePoint;
// WGCH-27/28/97: the authored sabotage ability; the escalation factor defaults to two when absent (WGCH-28).
struct SabotageAbilityProfile {
    std::string name;
    bool initially_enabled{true};
    math::Fixed cost_factor{math::Fixed::from_integer(2).value()};
    // WGCH-31/70/77: the authored absence (seconds) of a computer player's consumed saboteur, and of anyone's captured one, is drawn
    // between the two. A result of zero or less, as of an unauthored pair, selects the default hero absence.
    math::Fixed respawn_minimum{}, respawn_maximum{};
    friend bool operator==(const SabotageAbilityProfile&, const SabotageAbilityProfile&) = default;
};
// WGCH-20..24: the authored neutralization ability (curves, cost modifiers, absence ranges, permissions).
struct NeutralizeAbilityProfile {
    std::string name;
    bool initially_enabled{true};
    std::vector<AbilityCurvePoint> base_curve, history_curve, corruption_curve;
    math::Fixed minor_modifier{math::Fixed::from_integer(1).value()}, major_modifier{math::Fixed::from_integer(1).value()};
    math::Fixed actor_absence_min, actor_absence_max, target_absence_min, target_absence_max;
    bool can_minor{}, can_major{};
    friend bool operator==(const NeutralizeAbilityProfile&, const NeutralizeAbilityProfile&) = default;
};
// WGCH-27/97: authored per-structure-type sabotage prices (type order); below one is not a target.
struct SabotageStructureCost {
    TypeId type{};
    math::Fixed cost;
    friend bool operator==(const SabotageStructureCost&, const SabotageStructureCost&) = default;
};
// WGCH-20/22/52: authored per-hero-type neutralization cost and permissions (type order). A cost of 0 is a siphon bearer's type
// that authors none: only its siphon is a target then, never the hero on the map.
struct NeutralizationTarget {
    TypeId type{};
    math::Fixed cost;
    bool major_allowed{true}, minor_allowed{true};
    friend bool operator==(const NeutralizationTarget&, const NeutralizationTarget&) = default;
};
struct TheftAbilityProfile {
    std::vector<AbilityCurvePoint> availability, ground, space, difficulty;
    math::Fixed affinity_price, affinity_chance;
    std::vector<math::Fixed> absence_min, absence_max;
    bool initially_enabled{};
    friend bool operator==(const TheftAbilityProfile&, const TheftAbilityProfile&) = default;
};
struct TheftTechnology {
    TypeId type{};
    math::Fixed price;
    bool space{};
    friend bool operator==(const TheftTechnology&, const TheftTechnology&) = default;
};
struct TheftPlanet {
    PlanetId planet{};
    math::Fixed availability, difficulty;
    std::vector<TypeId> affinity_types;
    std::optional<bool> auto_capture_minor;
    friend bool operator==(const TheftPlanet&, const TheftPlanet&) = default;
};
// WGCH-143: authored destroyed base income, read when the control owner marks the planet ruined.
struct RuinedPlanetIncome {
    PlanetId planet{};
    math::Fixed credits;
    friend bool operator==(const RuinedPlanetIncome&, const RuinedPlanetIncome&) = default;
};
struct PreparedTheft {
    TypeId technology{};
    math::Fixed price, chance, absence;
    bool advance{};
    friend bool operator==(const PreparedTheft&, const PreparedTheft&) = default;
};
// WGCH-41/56/108, WGUI-19..25: authored ground spy, invoking the observer owner.
struct SpyAbilityProfile {
    std::string name, text_identity;
    std::uint64_t identity{1};
    math::Fixed duration;
    std::uint32_t mask{};
    bool initially_enabled{true}, causes_despawn{}, hero{};
    friend bool operator==(const SpyAbilityProfile&, const SpyAbilityProfile&) = default;
};
// WGUI-19/101: an authored Galactic_Automatic System_Spy_Ability applied while its source object sits at a planet.
struct AutoSpyProfile {
    std::string text_identity;
    std::uint64_t identity{1}; // source-key ability identity; unique per authored spy record
    math::Fixed duration, influence_range;
    std::uint32_t mask{};
    friend bool operator==(const AutoSpyProfile&, const AutoSpyProfile&) = default;
};
struct GalacticAbilityProfile {
    TypeId type{};
    BlackMarketBuyer market;
    bool named{}, respawn_whole_team{};
    bool initially_enabled{true};
    TypeId respawn_structure{};
    bool has_market{true};
    std::optional<TheftAbilityProfile> theft;
    std::optional<CorruptionAbilityProfile> corruption{};
    bool lifecycle_only{}; // named prerequisite scheduling metadata, no activation
    std::optional<HackAbilityProfile> hack{};
    std::optional<DestructionAbilityProfile> destruction{};
    std::optional<SabotageAbilityProfile> sabotage{};
    std::optional<NeutralizeAbilityProfile> neutralize{};
    std::optional<SpyAbilityProfile> spy{};
    std::vector<AbilityKind> ground_activated{}; // WGCH-157: authored Activation_Style membership
    std::vector<AutoSpyProfile> auto_spies{}; // initially enabled automatic spies, authored order
    std::optional<RemovalAbilityProfile> removal{};
    std::optional<SiphonAbilityProfile> siphon{};
    friend bool operator==(const GalacticAbilityProfile&, const GalacticAbilityProfile&) = default;
};
struct GalacticAbilitySetup {
    math::Fixed default_hero_absence;
    std::vector<GalacticAbilityProfile> profiles; // current type identity order
    std::vector<TheftTechnology> technologies; // original registration order
    std::vector<TheftPlanet> theft_planets; // planet identity order
    std::vector<std::string> activated_corruption_abilities{}; // authored routing order
    std::vector<CorruptionPlanet> corruption_planets{};
    std::vector<CorruptionPlayer> corruption_players{};
    std::vector<CorruptionPrerequisiteType> corruption_prerequisites{};
    std::vector<InitialCorruption> initial_corruption{}; // ordered initialization then authored overrides
    std::vector<RuinedPlanetIncome> ruined_income{}; // planet identity order, WGCH-143/176
    // WGCH-109/110/139: authored hack constants; an absent required type never matches, an absent cost is zero (unverified).
    TypeId hack_required_type{};
    math::Fixed hack_cost;
    std::vector<std::string> activated_hack_abilities{}; // authored routing order
    std::vector<std::string> activated_spy_abilities{}; // WGCH-152 preview routing; execution uses ground membership
    std::vector<std::string> activated_destruction_abilities{}; // WGCH-137/157 authored routing order
    std::vector<std::string> activated_sabotage_abilities{}, activated_neutralize_abilities{}; // WGCH-97 authored routing order
    std::vector<SabotageStructureCost> sabotage_costs{}; // ascending type
    std::vector<NeutralizationTarget> neutralization_targets{}; // ascending type
    // WGCH-22/52: every type with the authored generic-hero mark, ascending, with or without a profile. The named mark is the profile's.
    std::vector<TypeId> generic_hero_types{};
    bool multiplayer{}, fast_corruption{};
    std::vector<std::string> activated_removal_abilities{};
    std::vector<std::string> activated_siphon_abilities{}; // WGCH-39 preview routing; execution uses ground membership
    // WGCH-39/103: every type that authors Prevents_Minor_Credit_Siphons, ascending. A special structure of one keeps generic heroes
    // from siphoning at its planet.
    std::vector<TypeId> siphon_preventing_types{};
    friend bool operator==(const GalacticAbilitySetup&, const GalacticAbilitySetup&) = default;
};
struct PreparedAbility {
    std::uint64_t preparation{};
    EntityId actor{};
    PlanetId planet{};
    AbilityKind kind{AbilityKind::black_market};
    std::uint32_t choice{}, item{};
    math::Fixed price, absence;
    bool owned{};
    PreparedTheft theft;
    PreparedCorruption corruption{};
    // WGCH-96/92: sabotage structure identity, or neutralization victim, company type and prepared target absence. A
    // neutralization without a victim identity means the active credit siphon of `planet` (WGCH-20).
    EntityId target{};
    TypeId company{};
    math::Fixed target_absence;
    bool valid{true};
    friend bool operator==(const PreparedAbility&, const PreparedAbility&) = default;
};
enum class AbilityOutcome : std::uint8_t { purchased = 1, refused, cancelled };
struct AbilityResult {
    std::uint64_t request{}, preparation{};
    EntityId actor{};
    PlanetId planet{};
    PlayerId player{};
    std::uint32_t item{};
    AbilityOutcome outcome{};
    AbilityKind kind{AbilityKind::black_market};
    TypeId technology{};
    friend bool operator==(const AbilityResult&, const AbilityResult&) = default;
};
struct PreparedTarget {
    EntityId target{};
    TypeId company{};
    math::Fixed price, absence, target_absence;
    bool valid{true};
    friend bool operator==(const PreparedTarget&, const PreparedTarget&) = default;
};
struct AbilityPreparation {
    std::uint64_t id{};
    EntityId actor{};
    PlanetId planet{};
    std::vector<corruption_fixture::Offer> offers;
    math::Fixed absence;
    bool open{};
    AbilityKind kind{AbilityKind::black_market};
    std::vector<PreparedTheft> theft_choices;
    std::vector<PreparedCorruption> corruption_choices{};
    std::vector<PreparedTarget> target_choices{}; // sabotage structures or neutralization victims, prepared order
    friend bool operator==(const AbilityPreparation&, const AbilityPreparation&) = default;
};
struct AbilityActorState {
    EntityId actor{};
    TypeId type{};
    bool enabled{}, cancelled{};
    bool theft_enabled{}, theft_cancelled{};
    bool corruption_enabled{}, corruption_cancelled{};
    bool hack_enabled{}, hack_cancelled{};
    bool destruction_enabled{}, destruction_cancelled{};
    bool sabotage_enabled{}, sabotage_cancelled{}, neutralize_enabled{}, neutralize_cancelled{};
    bool spy_enabled{}, spy_cancelled{};
    std::vector<PlanetId> spy_targets{}; // WGCH-108: registered even after a refused insertion
    bool contested_check_disabled{}; // WGCH-58/160: false (the default) keeps the contested-orbit refusal armed
    bool removal_enabled{}, removal_cancelled{};
    bool siphon_enabled{}, siphon_cancelled{};
    friend bool operator==(const AbilityActorState&, const AbilityActorState&) = default;
};
struct SabotageHistory {
    PlanetId planet{};
    std::uint32_t count{};
    friend bool operator==(const SabotageHistory&, const SabotageHistory&) = default;
};
// WGCH-23/94: keyed by victim company type and the attacking player.
struct NeutralizationHistory {
    TypeId company{};
    PlayerId attacker{};
    std::uint32_t count{};
    friend bool operator==(const NeutralizationHistory&, const NeutralizationHistory&) = default;
};
struct GalacticAbilityState {
    std::uint64_t next_request{1};
    std::vector<AbilityActorState> actors; // live identity order; no idle census scan
    // One retained preparation/result per actor. A replaced preparation explicitly expires.
    std::vector<AbilityPreparation> preparations;
    std::vector<AbilityResult> results;
    std::vector<LiveCorruptionTransition> transitions{};
    std::vector<LiveCorruptionMission> missions{}; // request order; bounded retained receipts
    std::vector<CorruptionUsage> corruption_usage{};
    std::vector<PlanetAbilityEntitlements> planet_entitlements{}; // planet, then player
    std::vector<SabotageHistory> sabotage_history{}; // planet order, WGCH-28/30
    std::vector<NeutralizationHistory> neutralization_history{}; // (company, attacker) order, WGCH-94
    friend bool operator==(const GalacticAbilityState&, const GalacticAbilityState&) = default;
};

struct GalacticSetup {
    std::uint64_t seed{};
    // WGP-81/89: recorded opt-in for a solo presentation observer (zero: headless).
    SeatId interactive_seat{};
    std::array<std::uint8_t, 32> content_identity{};
    std::array<std::uint8_t, 32> campaign_identity{};
    std::vector<GalacticPlayer> players;
    std::vector<Seat> seats;
    std::vector<Planet> planets;
    std::vector<Route> routes;
    std::vector<Fleet> fleets;
    GalacticRules rules;
    bool debug_commands{};
    // DEV-43 (#9634): the room's agreed rule "Retreat is offered at the pending-battle prompt". Read only for a networked game (a
    // solo game's prompt follows the local tweak instead). False is the original's prompt (no Retreat). Recorded as a replay header
    // flag (absent = off, so older replays and saves read as off) and mixed into the session state only when on.
    bool pending_retreat_allowed{};
    // WST-D1: a networked game also runs story events that lack the `Multiplayer` flag (the host's RevisedFeatures.xml value,
    // off in the original). Recorded and hashed like the retreat rule.
    bool untagged_story_events{};
    bool space_fleet_grouping{};
    // WAR-01: the room's agreed auto-resolve option 0, "always": a networked game resolves every battle at once, without a prompt,
    // unless a campaign gate forces the battle to be fought (WAR-03). False asks (option 2). Recorded and hashed like the retreat rule.
    bool auto_resolve_always{};
    // #3148: which auto-resolve rules settle a battle. Recorded as replay header extension tag 20 and hashed, only when not the default.
    AutoResolveSelection auto_resolve_selection{};
    std::optional<FleetControlSetup> fleet_control{}; // opt-in GC extension tag 2
    std::optional<FiscalSetup> fiscal{}; // coordinator-reserved opt-in GC tag 6
    std::optional<PlayerEconomySetup> player_economy{}; // coordinator-reserved opt-in GC tag 3
    std::optional<ProductionSetup> production{}; // coordinator-reserved opt-in GC tag 7
    std::optional<SeatControlSetup> seat_control{}; // coordinator-reserved GC extension tag 5
    std::optional<MovementSetup> movement{}; // coordinator-reserved GC extension tag 4
    std::optional<PopulationCensus> census{}; // coordinator-reserved opt-in GC tag 10
    std::vector<OutcomeJournalEntry> outcomes{}; // coordinator-reserved replay tag 11
    std::optional<PoliticalControlSetup> control{}; // coordinator-reserved GC extension tag 8
    std::optional<ObserverSetup> observer{}; // coordinator-reserved GC extension tag 12
    std::optional<IncomeSetup> income;
    std::optional<EconomyCorruptionState> economy_corruption; // GC tag 15 / section 17
    std::optional<GalacticAbilitySetup> ability_host; // coordinator-reserved GC tag 17 / section 20
    std::optional<VictoryState> victory{}; // coordinator-reserved tag 14
    // Campaign planners always set transport explicitly. Standalone setup producers
    // may omit it to follow their existing victory/economy mode defaults.
    std::optional<bool> networked_transport{};
    // CGS-10: the first identity the start did not hand out, when no surviving object shows it: a level-one base cleared the
    // structure placed last. Zero otherwise (the frontier follows the highest object, and a recorded value that says only that is
    // refused). Recorded at the end of extension tag 2.
    EntityId first_free_entity_id{};
    // The first record of the campaign's start that the object budget left out, counted from one over the starting forces and then
    // the multiplayer heroes, in the order they are placed; every later record was left out too. Zero: the start fitted. Only the
    // story reads it (starting_creation_notices). Recorded after the frontier at the end of extension tag 2.
    std::uint64_t first_omitted_start_record{};
    [[nodiscard]] bool uses_network_transport() const noexcept {
        return networked_transport.value_or(victory ? victory->context.multiplayer
            : economy_corruption && economy_corruption->multiplayer);
    }
    friend bool operator==(const GalacticSetup&, const GalacticSetup&) = default;
};

// #10793: the engine's own highest tech level (the debug build's PLAYER_MAX_TECH_LEVEL).
inline constexpr std::int64_t engine_maximum_tech_level = 5;

// #10793: the highest tech level this galaxy supports: the engine's, or higher where the campaign (or the agreed custom
// setup) gives a player more. It comes from the agreed setup, so every peer, save load and replay has the same answer.
[[nodiscard]] inline std::int64_t supported_tech_level(const GalacticSetup& setup) noexcept {
    std::int64_t level = engine_maximum_tech_level;
    if (setup.player_economy) for (const auto& row : setup.player_economy->players) {
        level = level < row.current_tech ? row.current_tech : level;
        level = level < row.maximum_tech ? row.maximum_tech : level;
    }
    return level;
}

// Galactic session ticks are bounded so a replay's tick count always fits its limits: about 38
// days of galactic time at 30 frames a second.
inline constexpr std::uint64_t galactic_max_ticks = 100'000'000;
inline constexpr std::size_t galactic_max_objects = 1'000'000;
// #9283: identities the galaxy keeps for itself while a multiplayer child battle runs. The child's allocator starts above this
// block, so orders of a seat that stays out of the battle never meet the identities the battle allocates.
inline constexpr EntityId galactic_stayout_entity_block = 1ULL << 20;
// The most identities one held order may allocate; an order is refused unless this much of the block is still free.
inline constexpr EntityId galactic_stayout_order_headroom = 1ULL << 12;
inline constexpr std::size_t galactic_max_players = 64;
inline constexpr std::size_t galactic_max_seats = 256;
// Galactic admission has its own human-seat limit within the shared match capacity.
inline constexpr std::size_t galactic_max_human_seats = 8;
static_assert(galactic_max_human_seats <= sim::max_match_seats);
// One human faction per side (#8071 D1): the side count is bounded by the seat count here and by the campaign's
// playable factions at a higher layer.
inline constexpr std::size_t galactic_max_human_sides = galactic_max_human_seats;
static_assert(galactic_max_human_sides <= galactic_max_human_seats);
inline constexpr std::uint64_t galactic_max_commands = 10'000'000;

// Rejects, with a named EAWR-SIM-05xx diagnostic, any setup that breaks the rules above.
// `type_name` (may be empty) adds the authored name of a type to an income refusal (validate_income).
[[nodiscard]] core::Result<void> validate_setup(const GalacticSetup& setup, const std::function<std::string(TypeId)>& type_name = {});
// The highest identity any object of the setup has, over every table that holds objects. Validation and session creation both
// count from it, so they agree on `first_free_entity_id`.
[[nodiscard]] EntityId highest_entity_id(const GalacticSetup& setup);

// Galactic diagnostics (docs/galactic-architecture.md section 1): block EAWR-SIM-05xx.
namespace diagnostic_codes {
inline constexpr std::string_view invalid_setup = "EAWR-SIM-0501";
inline constexpr std::string_view invalid_command = "EAWR-SIM-0502";
inline constexpr std::string_view late_command = "EAWR-SIM-0503";
inline constexpr std::string_view command_order = "EAWR-SIM-0504";
inline constexpr std::string_view unknown_issuer = "EAWR-SIM-0505";
inline constexpr std::string_view resource_limit = "EAWR-SIM-0506";
inline constexpr std::string_view simulation_complete = "EAWR-SIM-0507";
inline constexpr std::string_view worker_failure = "EAWR-SIM-0508";
// The galactic replay (EAWRGCR, docs/galactic-replay-format.md).
inline constexpr std::string_view replay_malformed = "EAWR-SIM-0510";
inline constexpr std::string_view replay_version = "EAWR-SIM-0511";
inline constexpr std::string_view replay_resource_limit = "EAWR-SIM-0512";
inline constexpr std::string_view replay_order = "EAWR-SIM-0513";
inline constexpr std::string_view replay_command = "EAWR-SIM-0514";
} // namespace diagnostic_codes

} // namespace eawr::sim::galactic
