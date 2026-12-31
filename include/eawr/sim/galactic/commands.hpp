#pragma once

#include "eawr/core/text.hpp"
#include "eawr/sim/galactic/types.hpp"

#include <compare>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// The command envelope of a game session (ADR-015, ADR-020; docs/galactic-architecture.md
// section 4). Every player, AI and script action is one typed GameCommand issued by a seat, in
// canonical (tick, seat, sequence) order; presentation state is never a command.
namespace eawr::sim::galactic {

enum class CommandLayer : std::uint8_t {
    session = 1,  // pause, speed, save, resign, battle choice, dialogs, seats, debug
    galactic = 2, // galaxy actions, executed by GalacticSession
    tactical = 3, // the battle's tactical opcodes, executed by the child battle
};

// Session-layer opcodes, coordinator-reserved as one block: 1..18 below, 19..61 kept for the
// wave-3 walks' additions, 62..63 the debug commands. Its own number space.
namespace session_opcodes {
inline constexpr std::uint16_t pause = 1;
inline constexpr std::uint16_t resume = 2;
inline constexpr std::uint16_t set_strategic_speed = 3;
inline constexpr std::uint16_t set_tactical_speed = 4;
inline constexpr std::uint16_t save_request = 5;
inline constexpr std::uint16_t resign = 6;
inline constexpr std::uint16_t battle_choice = 7;
inline constexpr std::uint16_t battle_vote = 8;
inline constexpr std::uint16_t dialog_acknowledge = 9;
inline constexpr std::uint16_t victory_continue = 10;
inline constexpr std::uint16_t seat_leave = 11;
inline constexpr std::uint16_t seat_rejoin = 12;
inline constexpr std::uint16_t post_load_fixup = 13; // coordinator-reserved
inline constexpr std::uint16_t battle_join_side = 14; // coordinator-reserved
inline constexpr std::uint16_t auto_resolve_withdraw = 15; // WGM-182, conflict owner
inline constexpr std::uint16_t invasion_accept = 16; // coordinator-reserved, GCMP-04, WGP-89
inline constexpr std::uint16_t gui_click = 17; // WST-37: a clicked HUD component raised as a story event (provisional number, coordinator to confirm)
inline constexpr std::uint16_t corruption_dialog_opened = 18; // WGCH-121
inline constexpr std::uint16_t seat_admit = 19; // #7869: a human seat joins a loaded save (load prologue only; GC lane 2026-11-18)
inline constexpr std::uint16_t debug_console = 20; // DC-3 #8377: one typed debug envelope {verb, version, args}; replaces one-opcode-per-cheat
inline constexpr std::uint16_t battle_view_ready = 21; // #8449: the issuing seat's battle scene is loaded (all-peers-ready gate)
inline constexpr std::uint16_t pending_battle_retreat = 22; // DEV-43
inline constexpr std::uint16_t set_auto_resolve = 23;
inline constexpr std::uint16_t first_reserved = 24;
inline constexpr std::uint16_t last_reserved = 61;
inline constexpr std::uint16_t debug_set_planet_owner = 62;
inline constexpr std::uint16_t debug_set_fleet_orbit = 63;
inline constexpr std::uint16_t story_speech_done = 64; // WST-109: a story speech line finished (GC allocation 12-01; 20 is debug_console)
inline constexpr std::uint16_t conflict_zoom_done = 65; // #9377 WGM-43..47: SP conflict zoom-in finished (GC allocation 12-04)
inline constexpr std::uint16_t story_battle_speech_done = 66; // WST-121: a story battle's speech line finished (next free after 65)
inline constexpr std::uint16_t story_escape = 67; // WST-122: Escape during a story battle's cinematic (next free after 65)
inline constexpr std::uint16_t story_land_mission_begin = 68; // WST-123: Begin on a story land mission's banner (next free after 65)
inline constexpr std::uint16_t tray_refresh = 69; // docs/ui/tray-lua-api.md: ask the seat's tray scripts to apply their choice again (SK allocation 12-10)
inline constexpr std::uint16_t seat_kick = 70; // #11147: the host removed a departed player
inline constexpr std::uint16_t story_movie_done = 71; // WST-73: a story full-screen movie ended (#11397)
} // namespace session_opcodes

// Galactic-layer opcodes, coordinator-reserved as one block: additions below, remaining IDs kept for the
// wave-3 walks' additions. A number space separate from the tactical opcodes.
namespace galactic_opcodes {
inline constexpr std::uint16_t create_fleet = 1;        // WGM-08
inline constexpr std::uint16_t add_members = 2;         // WGM-09
inline constexpr std::uint16_t remove_members = 3;      // WGM-10/12
inline constexpr std::uint16_t merge_fleets = 4;        // WGM-11
inline constexpr std::uint16_t move_fleet = 5;          // WGM-23, WGM-84/85, WGM-37
inline constexpr std::uint16_t set_orbit_slot = 6;      // WGM-15
inline constexpr std::uint16_t production = 7;          // coordinator-reserved, WGEP-18..46
inline constexpr std::uint16_t observer_intelligence = 11; // coordinator-reserved, WGUI-01..24
inline constexpr std::uint16_t land_transports = 8;     // WGM-13, WGM-39/40
inline constexpr std::uint16_t buy = 9;                 // WGEP-18..30
// WGEP-45/56: index/type cancellation uses the production opcode, without separate aliases.
inline constexpr std::uint16_t black_market_prepare = 12; // WGEP-55/58, WGCH-37/38
inline constexpr std::uint16_t black_market_buy = 13;
inline constexpr std::uint16_t special_prepare = 14;    // WGCH-01..10, 20..42, 57..59
inline constexpr std::uint16_t special_execute = 15;
inline constexpr std::uint16_t special_cancel = 16;
inline constexpr std::uint16_t ability = 17;            // WGM-14/83, WGCH
inline constexpr std::uint16_t launch_from_surface = 18; // coordinator-reserved (#2880), WGM-13, WGUI-55
inline constexpr std::uint16_t sell_object = 19; // GHUD-S84: coordinator-reserved identity sale
inline constexpr std::uint16_t transfer_fleet_members = 20; // GHUD-S86
inline constexpr std::uint16_t recheck_orbit = 21; // WGM-154, script request at an existing orbit
inline constexpr std::uint16_t launch_fleet = 22; // WGM-199
inline constexpr std::uint16_t set_pathfinder = 23; // WGT-06/40, GHUD-R43/44
inline constexpr std::uint16_t ground_deploy = 24; // WGCH-155/156: supplied identity + planet
inline constexpr std::uint16_t transfer_surface = 25; // GGS-05/06: coordinator-reserved
inline constexpr std::uint16_t set_ground_layout = 26;
inline constexpr std::uint16_t land_units = 27;
inline constexpr std::uint16_t first_reserved = 28;
inline constexpr std::uint16_t last_reserved = 127;
} // namespace galactic_opcodes

// The tactical retreat (WGM-64, WR-42..48): tactical replay opcode 28, CommandKind 23,
// coordinator-reserved; the tactical return and retreat work implements it.
inline constexpr std::uint8_t tactical_retreat_opcode = 28;
// #10201: bit 8 of a tactical-layer opcode on the wire marks a call-in serviced in the paused frame (TacticalLayerCommand::paused).
inline constexpr std::uint16_t tactical_paused_flag = 0x100;

// Pause and resume the galaxy (WGM-05/06): a nested counter. Any active human seat.
struct PauseGalaxy {
    friend constexpr bool operator==(const PauseGalaxy&, const PauseGalaxy&) noexcept = default;
};
struct ResumeGalaxy {
    friend constexpr bool operator==(const ResumeGalaxy&, const ResumeGalaxy&) noexcept = default;
};
// WGP-81/89: close only the summary belonging to this conflict and issuing seat.
struct BattleSummaryAcknowledge {
    EntityId conflict{};
    friend bool operator==(const BattleSummaryAcknowledge&, const BattleSummaryAcknowledge&) = default;
};
// WGS-P03: the trusted session service records departures/reconnects at an agreed tick.
// The envelope identifies the affected seat; no player may remove another seat.
struct SeatLeave { friend bool operator==(const SeatLeave&, const SeatLeave&) = default; };
struct SeatRejoin { friend bool operator==(const SeatRejoin&, const SeatRejoin&) = default; };
// #11147 (project rule): the host removed the person who played `seat`, a departed human seat. The envelope is the host's own
// seat; who the host is, is checked where the command is admitted from the network. It changes no state: the seat stays
// free, and every peer learns of the removal at the same tick.
struct SeatKick {
    SeatId seat{};
    friend constexpr bool operator==(const SeatKick&, const SeatKick&) noexcept = default;
};
// WGS-P10 (project rule, legacy #7869): a human seat that joins a loaded multiplayer save, or (WGS-P12) a running game at an
// agreed tick. Part of the load prologue only (like PostLoadFixup), never admitted from a peer: the envelope's seat is the NEW seat id
// (above every existing id), the payload names the faction it plays, its lobby slot and its human side.
// A faction that already has a human seat keeps its side; a faction without one (an AI or passive
// faction taken over) starts the next side, up to galactic_max_human_seats humans in all. The faction's controller turns
// human and its AI issuer stops acting; its AI configuration and state stay in the saved state.
struct SeatAdmit {
    PlayerId player{};
    std::uint32_t lobby_slot{};
    HumanSideId human_side{};
    friend constexpr bool operator==(const SeatAdmit&, const SeatAdmit&) noexcept = default;
};
// Owner rules D11-D13 (legacy #8082): the issuing seat, which is not in the battle, joins one of its two fighting sides.
// One decision per seat; pending is service-owned state and cannot be selected.
struct JoinBattleSide {
    EntityId conflict{};
    BattleJoinSide side{BattleJoinSide::first};
    friend bool operator==(const JoinBattleSide&, const JoinBattleSide&) = default;
};

// #8449 (project policy, no retail counterpart): the issuing human seat reports that its battle scene is loaded. A multiplayer
// child battle stays at tick zero until every active human seat has reported or the readiness deadline has passed.
struct BattleViewReady {
    EntityId conflict{};
    friend bool operator==(const BattleViewReady&, const BattleViewReady&) = default;
};

// WGS-33..35: quick/autosave admission is separate from the ordinary save-event route.
// A prebattle callback is issued before the conflict service changes its invasion context.
struct SaveRequest {
    std::int64_t slot{};
    bool quick{}, autosave{}, prebattle{};
    friend constexpr bool operator==(const SaveRequest&, const SaveRequest&) noexcept = default;
};
// Internal restore prologue, never admitted as a player command. Runtime checkpoints preserve
// pause exactly; player loads explicitly request WGS-43/61 normalization and WGS-63/64 context, and `fog_on` turns the
// campaign's fog of war on again (WST-42).
struct PostLoadFixup {
    std::uint32_t pause_depth{};
    bool resume{}, pending_battle{}, autosave{}, fog_on{};
    friend constexpr bool operator==(const PostLoadFixup&, const PostLoadFixup&) noexcept = default;
};

// The strategic or tactical speed setting (WGS-04/41): a Q24 factor over 30 ticks a second. Pacing
// only until the speed capture (WGM-U02) shows a per-tick effect: it changes no rule and no state
// hash. Any active human seat. The factor is in (0, 16]; the original's settings are unverified.
inline constexpr std::int64_t max_speed_factor_raw = std::int64_t{16} << 24;
// The fast-forward button's strategic factor (WGM-210): the debug build's fast forward replaces the
// target with 120 ticks a second against the nominal 30 (TM-03), so 4x. Pacing only. With more than
// one active human seat the sim refuses this factor (TM-04).
inline constexpr std::int64_t fast_forward_factor_raw = std::int64_t{4} << 24;
// #5355: the shared strategic and tactical (battle child) speed with more than one active human seat. The
// debug build's network speed settings top out at 4 = 60 frames a second (MP-06, TM-01), so 2x against the
// nominal 30; the sim refuses a larger factor of either clock from any seat while several humans are active.
inline constexpr std::int64_t multiplayer_speed_max_raw = std::int64_t{2} << 24;
struct SetSpeed {
    bool tactical{};
    math::Fixed factor{};
    friend constexpr bool operator==(const SetSpeed&, const SetSpeed&) noexcept = default;
};

// Debug: sets a planet's owner directly. Any active seat; setup flag only.
struct DebugSetPlanetOwner {
    PlanetId planet{};
    PlayerId owner{};
    friend constexpr bool operator==(const DebugSetPlanetOwner&, const DebugSetPlanetOwner&) noexcept = default;
};

// Debug: moves a fleet to another planet's orbit at once. Authorized by the faction: the seat's
// player must own the fleet. Setup flag only.
struct DebugSetFleetOrbit {
    FleetId fleet{};
    PlanetId planet{};
    friend constexpr bool operator==(const DebugSetFleetOrbit&, const DebugSetFleetOrbit&) noexcept = default;
};

// A tactical command for one battle: the conflict it belongs to, the tactical opcode and the
// command's body bytes exactly as the tactical replay encodes them. A command for an ended or
// another battle is rejected, so a late click never reaches the next battle.
//
// #10201: `paused` marks a reinforcement call-in a solo player made while the battle was paused. It ran in the paused frame,
// between two session ticks, before any command of its own tick (TacticalSession::reinforce_in_paused_frame); a replay and a
// restore run it there again. On the wire the flag is bit 8 of the layer's opcode (0x100 | the tactical opcode).
struct TacticalLayerCommand {
    EntityId conflict{};
    std::uint8_t opcode{};
    std::vector<std::uint8_t> body;
    bool paused{};
    friend bool operator==(const TacticalLayerCommand&, const TacticalLayerCommand&) = default;
};

// Existing identities, never spawn requests. Ordered member lists are not re-sorted.
struct CreateFleet {
    PlanetId planet{};
    std::vector<EntityId> members;
    std::uint8_t slot{};
    friend bool operator==(const CreateFleet&, const CreateFleet&) = default;
};
struct AddFleetMembers {
    FleetId fleet{};
    std::vector<EntityId> members;
    friend bool operator==(const AddFleetMembers&, const AddFleetMembers&) = default;
};
struct RemoveFleetMembers {
    FleetId fleet{};
    std::vector<EntityId> members;
    friend bool operator==(const RemoveFleetMembers&, const RemoveFleetMembers&) = default;
};
struct MergeFleets {
    FleetId source{}, target{};
    friend bool operator==(const MergeFleets&, const MergeFleets&) = default;
};
// WGT-40: one direct orbital member, or zero to clear the fleet slot.
struct SetFleetPathfinder {
    FleetId fleet{};
    EntityId member{};
    friend bool operator==(const SetFleetPathfinder&, const SetFleetPathfinder&) = default;
};
struct SetFleetOrbitSlot {
    FleetId fleet{};
    std::uint8_t slot{};
    friend bool operator==(const SetFleetOrbitSlot&, const SetFleetOrbitSlot&) = default;
};

// GHUD-S86: stable direct membership, including a type stack spread across
// several live fleets displayed together in one orbit card.
struct FleetMemberRef {
    FleetId fleet{};
    EntityId member{};
    friend bool operator==(const FleetMemberRef&, const FleetMemberRef&) = default;
};
struct TransferFleetMembers {
    std::vector<FleetMemberRef> members;
    FleetId target{}; // zero creates one fleet at the source planet in `slot`
    std::uint8_t slot{}; // canonically zero when target is nonzero
    friend bool operator==(const TransferFleetMembers&, const TransferFleetMembers&) = default;
};

enum class ProductionAction : std::uint8_t { buy = 0, cancel_index = 1, cancel_type = 2, stop = 3 };
struct SellObject {
    PlanetId planet{};
    EntityId object{};
    friend bool operator==(const SellObject&, const SellObject&) = default;
};
struct ProductionCommand {
    PlanetId planet{};
    TypeId type{};
    ProductionAction action{};
    ProductionDomain domain{};
    std::uint32_t index{};
    // WGEP-45: optional identity guard for a displayed indexed cancel. Absent
    // preserves the original replay's type/index command semantics.
    std::optional<EntityId> target_build_id{};
    friend bool operator==(const ProductionCommand&, const ProductionCommand&) = default;
};
// WGM-154: script-only planet/fleet dispatch; never supplies a lane meeting point.
struct RecheckOrbit {
    EntityId target{};
    friend bool operator==(const RecheckOrbit&, const RecheckOrbit&) = default;
};
struct MoveFleet {
    FleetId fleet{};
    std::vector<PlanetId> path; // WGM-88: accepted graph path, source first
    std::optional<std::uint8_t> destination_slot;
    bool raid{}; // WGM-37: explicit overview raid order, ordinary movement defaults false
    EntityId destination_actor{}; // WGM-14/34: original supplied actor/container only
    bool straight{}; // WGM-218: a movement block's one-hop move-to-object order, planet centre to planet centre
    friend bool operator==(const MoveFleet&, const MoveFleet&) = default;
};

struct GroundLayoutChange {
    EntityId object{};
    std::optional<std::uint32_t> marker;
    friend bool operator==(const GroundLayoutChange&, const GroundLayoutChange&) = default;
};
struct SetGroundLayout {
    PlanetId planet{};
    std::vector<GroundLayoutChange> entries;
    friend bool operator==(const SetGroundLayout&, const SetGroundLayout&) = default;
};
struct LandUnits {
    PlanetId planet{};
    std::vector<EntityId> units;
    friend bool operator==(const LandUnits&, const LandUnits&) = default;
};
struct LandFleet {
    FleetId fleet{};
    PlanetId planet{};
    friend bool operator==(const LandFleet&, const LandFleet&) = default;
};

// WGM-182: sending seat identifies the player; no presentation destination.
struct AutoResolveWithdraw {
    EntityId conflict{};
    friend bool operator==(const AutoResolveWithdraw&, const AutoResolveWithdraw&) = default;
};
struct BattleChoice {
    EntityId conflict{};
    bool tactical{};
    friend bool operator==(const BattleChoice&, const BattleChoice&) = default;
};
// DEV-43: the issuing seat requests withdrawal from the pending conflict.
struct SetAutoResolve {
    AutoResolveSelection selection{};
    friend bool operator==(const SetAutoResolve&, const SetAutoResolve&) = default;
};
struct PendingBattleRetreat {
    EntityId conflict{};
    friend bool operator==(const PendingBattleRetreat&, const PendingBattleRetreat&) = default;
};
// WGP-89 / GCMP-04: the sending seat accepts the prepared invasion selection of a finished conflict.
// Every peer decides it at execution from the agreed session state; no payload field names a fleet or a
// transport, because the selection is retained session state (WGP-88/136).
struct InvasionAccept {
    EntityId conflict{};
    friend bool operator==(const InvasionAccept&, const InvasionAccept&) = default;
};

// WST-37: a click on a named HUD component, raised to the issuing seat's plots as STORY_CLICK_GUI. The name is
// the authored component name; the story matches it case-insensitively. It changes no sim state of its own.
inline constexpr std::size_t max_gui_component_name = 96;
// The most GuiClick commands one seat may have executed in one session tick (#5857). A human cannot reach it. It is a
// safety cap, not the loop stop: a forced press does not raise a click (the debug build's FORCE_CLICK_GUI reward calls
// only the control's click slot, WST-75), so forced presses cannot feed each other, and a 1-to-1 chain of them never
// forms. The command is counted where it executes, so every peer and every replay drops the same clicks. A dropped
// click is reported as a diagnostic and never ends the match.
inline constexpr unsigned max_gui_clicks_per_tick = 8;
// #7826: the galactic play/pause control. A story's FORCE_CLICK_GUI naming it changes the clock inside the session (see
// GalacticSession::story_toggle_pause), not through a HUD press. It is the engine's own control, not mod data; the viewer's
// press action uses the same name. A control name matches case-insensitively, like every forced press.
inline constexpr std::string_view pause_control_name = "b_play_pause";
[[nodiscard]] inline bool is_pause_control(const std::string_view name) noexcept {
    return core::iequals(name, pause_control_name);
}
// WGCH-121: the viewer reports an actual dialog opening; this never prepares an ability.
struct CorruptionDialogOpened {
    PlanetId planet{};
    friend bool operator==(const CorruptionDialogOpened&, const CorruptionDialogOpened&) = default;
};
// DC-3 #8377: the one typed debug envelope. Parsing and name resolution happen on the issuing machine; the wire carries
// the verb id, its version and fixed-size typed args (at most 256 bytes). Applied only where the agreed setup permits
// (debug_console.hpp); the verbs are a numbered registry (docs/registries/console-verbs.json).
struct DebugConsoleCommand {
    std::uint16_t verb{};
    std::uint8_t version{1};
    std::vector<std::uint8_t> args;
    friend bool operator==(const DebugConsoleCommand&, const DebugConsoleCommand&) = default;
};
struct GuiClick {
    std::string component;
    friend bool operator==(const GuiClick&, const GuiClick&) = default;
};
// WST-109: the presentation's report that a story speech line (story::SpeechLine::line) finished playing or could not start.
// Every peer decides it at the agreed tick: the line leaves the queue only while it is still the front one, so a report for a
// line that was killed meanwhile, or that another seat reported first, changes nothing.
struct StorySpeechDone {
    std::uint64_t line{};
    friend bool operator==(const StorySpeechDone&, const StorySpeechDone&) = default;
};
// WST-121: the same report for a line of a story battle's own plot (the battle's speech queue), named by the battle it belongs to
// so a late report never reaches the next battle.
struct StoryBattleSpeechDone {
    EntityId conflict{};
    std::uint64_t line{};
    friend bool operator==(const StoryBattleSpeechDone&, const StoryBattleSpeechDone&) = default;
};
// WST-73: the presentation's report that the story's full-screen movie (story::State::movie) ended: it ran out, was skipped or could
// not play. A report for a movie that a newer START_MOVIE replaced, or that was reported already, changes nothing.
struct StoryMovieDone {
    std::uint64_t movie{};
    friend bool operator==(const StoryMovieDone&, const StoryMovieDone&) = default;
};
// WST-122: the player pressed Escape while a story battle's cinematic ran; the battle plot's script hears Story_Handle_Esc.
struct StoryEscape {
    EntityId conflict{};
    friend bool operator==(const StoryEscape&, const StoryEscape&) = default;
};
// WST-123: the player pressed Begin on the banner of a story game's land corruption mission (its host request); the
// mission is played as won.
struct StoryLandMissionBegin {
    std::uint64_t request{};
    friend bool operator==(const StoryLandMissionBegin&, const StoryLandMissionBegin&) = default;
};
// docs/ui/tray-lua-api.md (a project addition): the seat's screen started or came back (new game, load, rejoin, hot
// join), so its build-tray filter is gone. The story scripts of the seat's player hear EawrTray_On_Refresh. It changes
// no world state of its own, and a HUD sends it only when a loaded script names that function.
struct TrayRefresh {
    friend bool operator==(const TrayRefresh&, const TrayRefresh&) = default;
};

// #9377 / WGM-43, GFS-18: a single-player space conflict waits for the camera's zoom-in to the contested planet before the
// arbitration tail runs. The presentation sends this when that zoom finished (or has nothing to do); the conflict is released
// at the agreed tick only while it is still the waiting one, so a late, duplicate or foreign report changes nothing.
struct ConflictZoomDone {
    EntityId conflict{};
    friend bool operator==(const ConflictZoomDone&, const ConflictZoomDone&) = default;
};

struct PrepareBlackMarket {
    EntityId buyer{};
    PlanetId planet{};
    friend bool operator==(const PrepareBlackMarket&, const PrepareBlackMarket&) = default;
};
struct BuyBlackMarket {
    EntityId buyer{};
    std::uint32_t index{};
    friend bool operator==(const BuyBlackMarket&, const BuyBlackMarket&) = default;
};
// WGCH-155/156: resolve the live bearer at execution, never retain an inner actor.
struct DeployGroundAbility {
    EntityId actor{};
    PlanetId planet{};
    friend bool operator==(const DeployGroundAbility&, const DeployGroundAbility&) = default;
};
struct PrepareGalacticAbility {
    EntityId actor{};
    PlanetId planet{};
    AbilityKind kind{AbilityKind::black_market};
    friend bool operator==(const PrepareGalacticAbility&, const PrepareGalacticAbility&) = default;
};
struct ExecutePreparedAbility {
    PreparedAbility prepared;
    friend bool operator==(const ExecutePreparedAbility&, const ExecutePreparedAbility&) = default;
};
struct CancelGalacticAbility {
    EntityId actor{};
    std::uint64_t preparation{};
    friend bool operator==(const CancelGalacticAbility&, const CancelGalacticAbility&) = default;
};
// WGM-13/WGUI-55 (#2880): the seat's ordinary surface-to-orbit launch. It moves the issuer's landed
// transports, in the listed order, into one orbital fleet through the same admission as the native
// launch: `target` adds them to that orbit fleet, zero creates a fleet at their planet in `slot`.
// All-or-nothing; a refusal leaves every unit on the surface. That atomicity is our choice, not a sourced
// retail rule: WGUI-54 sends one callback per multiselected widget and WGA-227's AI launch is explicitly
// non-atomic, and retail's outcome for a refused member of a group is unverified. Never an invasion or a movement.
struct LaunchFromSurface {
    std::vector<EntityId> units;
    FleetId target{};
    std::uint8_t slot{}; // creation slot (0..2); canonically zero when a target fleet is named
    friend bool operator==(const LaunchFromSurface&, const LaunchFromSurface&) = default;
};
// WGM-199: the sim resolves the new fleet identity. Launch remains committed
// when movement refuses; source-orbit conflict suppresses movement.
struct LaunchFleet {
    std::vector<EntityId> units;
    std::vector<PlanetId> path;
    std::optional<std::uint8_t> destination_slot;
    EntityId destination_actor{};
    friend bool operator==(const LaunchFleet&, const LaunchFleet&) = default;
};
// GGS-05/06: launch the listed surface identities, travel, then request landing.
// The source is path.front(); the destination surface is path.back().
struct TransferSurface {
    std::vector<EntityId> units;
    std::vector<PlanetId> path;
    friend bool operator==(const TransferSurface&, const TransferSurface&) = default;
};
using CommandPayload =
    std::variant<PauseGalaxy, ResumeGalaxy, SetSpeed, DebugSetPlanetOwner, DebugSetFleetOrbit, TacticalLayerCommand,
        SaveRequest, PostLoadFixup, SeatAdmit, CreateFleet, AddFleetMembers, RemoveFleetMembers, MergeFleets, SetFleetOrbitSlot,
        ProductionCommand, SellObject, SeatLeave, SeatRejoin, JoinBattleSide, BattleViewReady, RecheckOrbit, MoveFleet, LandFleet, BattleChoice, AutoResolveWithdraw, ObserverCommand,
        PrepareBlackMarket, BuyBlackMarket, PrepareGalacticAbility, ExecutePreparedAbility, CancelGalacticAbility,
        LaunchFromSurface, LaunchFleet, TransferSurface, SetFleetPathfinder, TransferFleetMembers, BattleSummaryAcknowledge, InvasionAccept, DeployGroundAbility, SetGroundLayout, LandUnits, GuiClick, CorruptionDialogOpened, DebugConsoleCommand,
        StorySpeechDone, ConflictZoomDone, PendingBattleRetreat, SetAutoResolve, StoryBattleSpeechDone, StoryEscape, StoryLandMissionBegin,
        TrayRefresh, SeatKick, StoryMovieDone>;

struct CommandOrderKey {
    std::uint64_t tick{};
    SeatId seat{};
    std::uint64_t sequence{};
    friend constexpr auto operator<=>(const CommandOrderKey&, const CommandOrderKey&) noexcept = default;
};

struct GameCommand {
    CommandOrderKey key;
    CommandPayload payload;
    friend bool operator==(const GameCommand&, const GameCommand&) = default;
};

// #7869: the SeatAdmit load-prologue commands that seat extra humans, in order, on the factions listed in
// `extra_players` (one entry per extra human; a faction may repeat). A pure function of the seat table the
// checkpoint restored and that ordered list, so every peer derives the same commands: new seat ids count up from
// one above the highest existing id, the slot is the faction's own lobby slot, the side is the faction's human side,
// or, for a faction without a human seat, the next free side (repeats of that faction share it). Nothing here
// judges the roster: the session refuses a ninth human when the commands are applied.
[[nodiscard]] std::vector<GameCommand> plan_seat_admissions(
    std::span<const Seat> seats, std::span<const PlayerId> extra_players, std::uint64_t tick);

[[nodiscard]] CommandLayer layer_of(const CommandPayload& payload) noexcept;
[[nodiscard]] std::uint16_t opcode_of(const CommandPayload& payload) noexcept;

// The payload's canonical bytes (docs/galactic-replay-format.md), and the payload of a layer,
// opcode and bytes: a reserved number without an implementation, an unknown number or a body of
// the wrong length gives nothing.
[[nodiscard]] std::vector<std::uint8_t> encode_payload(const CommandPayload& payload);
[[nodiscard]] std::optional<CommandPayload> decode_payload(
    CommandLayer layer, std::uint16_t opcode, const std::vector<std::uint8_t>& bytes);

} // namespace eawr::sim::galactic
