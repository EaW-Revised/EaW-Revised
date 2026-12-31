#pragma once

#include "eawr/sim/tactical/instance.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/shared_list.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/retreat.hpp"
#include "eawr/sim/tactical/tsw.hpp"
#include "eawr/sim/tactical/victory.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include <utility>

// The published, read-only view of one completed tactical tick. Presentation reads only this
// header's types; it never sees the session that produced them (UI-07 boundary,
// tools/check_presentation_boundary.py).
namespace eawr::sim::tactical {
namespace checkpoint_detail { struct Access; }

// A killed craft spinning away (#447, docs/behaviour/space-fighter-deaths.md SP rules). It left
// the session with its unit_destroyed event, so it is no instance: nothing targets, selects or
// counts it. Presentation draws the craft here until its spin_away_ended event. The facing is
// FoC's roll, pitch (positive lowers the nose) and yaw in degrees (FM-02); transform is the same
// pose as an instance transform. visible_to as for an instance.
struct SpinningCraft {
    EntityId entity_id{};
    TypeId type_id{};
    PlayerId owner{};
    math::Mat3x4 fixed_transform{};
    math::Fixed roll{};
    math::Fixed pitch{};
    math::Fixed yaw{};
    std::uint64_t visible_to{};
    friend bool operator==(const SpinningCraft&, const SpinningCraft&) = default;
};

// #424: a squadron's attack target (its team container's, FT-01), for presentation: the world UI
// lays out the icons of dogfighting squadrons (docs/behaviour/foc-battle-world-ui.md WU-25).
struct SquadronTarget {
    EntityId squadron{};
    EntityId target{};
    bool closing{};  // FA-01: its leader closes on the target beyond the strafe reach
    // #457: the sim's combat cell the squadron records (space-fighters FD-02), and whether it
    // joined it (FD-03).
    bool recorded{};
    bool joined{};
    std::int32_t cell_x{};
    std::int32_t cell_y{};
    friend constexpr bool operator==(const SquadronTarget&, const SquadronTarget&) noexcept = default;
};

struct SnapshotPlayer {
    PlayerId player_id{};
    TeamId team_id{};
    bool neutral{}; // WHZ-51: relationship metadata, derived from the bound faction data
    bool radar_enabled{}; // WRAD-02: enemy minimap permission, independent of world fog.
    friend constexpr bool operator==(const SnapshotPlayer&, const SnapshotPlayer&) noexcept = default;
};

// WHZ-51: ordinary combat excludes either neutral player and players on the same team.
// Both simulation and presentation use the same immutable player relationship table.
[[nodiscard]] bool players_hostile(std::span<const SnapshotPlayer> players, PlayerId owner, PlayerId target,
    const CombatTable* content = nullptr) noexcept;
[[nodiscard]] bool players_allied(std::span<const SnapshotPlayer> players, PlayerId owner, PlayerId target,
    const CombatTable* content = nullptr) noexcept;

// A borrowed view, valid as long as its snapshot. Standalone rosters use teams.
class SnapshotRelations {
public:
    SnapshotRelations() = default;
    SnapshotRelations(const std::vector<SnapshotPlayer>& players) : players_(players) {}
    template<std::size_t N>
    SnapshotRelations(const std::array<SnapshotPlayer, N>& players) : players_(players) {}
    [[nodiscard]] static SnapshotRelations teams(std::span<const SnapshotPlayer> players) {
        return {players, nullptr};
    }
    [[nodiscard]] auto begin() const noexcept { return players_.begin(); }
    [[nodiscard]] auto end() const noexcept { return players_.end(); }
    [[nodiscard]] bool allied(PlayerId from, PlayerId to) const noexcept {
        return players_allied(players_, from, to, table_);
    }
    [[nodiscard]] bool hostile(PlayerId from, PlayerId to) const noexcept {
        return players_hostile(players_, from, to, table_);
    }

private:
    friend class TacticalSnapshot;
    SnapshotRelations(std::span<const SnapshotPlayer> players, const CombatTable* table)
        : players_(players), table_(table) {}
    std::span<const SnapshotPlayer> players_;
    const CombatTable* table_{};
};

// Immutable published copy of one completed tick: the players in ascending ID order,
// ascending-ID instances with their per-player visibility, and the events emitted while
// executing the frame that completed it (none for the tick-zero snapshot). Combat events (#73)
// are the targeting phase's acquisitions and shots, in ascending shooter ID, then weapon order.
// Projectiles (#74) are those in flight after the tick, ascending ID, for presentation (#80).
// Once a battle is decided (#77) every later snapshot carries its outcome.
// WBF-45: lifetime deaths survive the bounded live event history. These derived
// presentation rows never influence simulation decisions or canonical bytes.
struct BattleLoss {
    PlayerId owner{};
    TypeId type{};
    PlayerId killer{};
    std::uint64_t count{};
    std::uint64_t tick{};
    friend bool operator==(const BattleLoss&, const BattleLoss&) = default;
};

struct BattleProduction {
    PlayerId owner{};
    TypeId type{};
    std::uint64_t tick{};
    friend bool operator==(const BattleProduction&, const BattleProduction&) = default;
};

// WPR-30/31: accepted economy actions, retained for presentation across render stalls.
// These notifications do not participate in canonical bytes or replay hashes.
struct BattleEconomyCue {
    enum class Kind : std::uint8_t { started, cancelled, unit_cap, arrival, departure_jump };
    PlayerId owner{};
    TypeId type{};
    std::uint64_t tick{};
    Kind kind{};
    math::Vec3 position{}; // frame-35 position/visibility for an arrival, even after a render stall; a departure's start point
    std::uint64_t visible_to{};
    friend bool operator==(const BattleEconomyCue&, const BattleEconomyCue&) = default;
};

// WSL-29: copied presentation timer; excluded from canonical bytes/hashes.
struct GarrisonTimerView {
    PlayerId player{};
    std::uint32_t duration_frames{};
    std::optional<std::uint64_t> due_frame;
    bool operator==(const GarrisonTimerView&) const = default;
};

// WLAB-42, WLAB-55, WLAB-67, WLAB-68: one row per victim of a running drain, Force lightning, hack or repair, in activation order.
// The first row of a caster names its first victim. Presentation only, excluded from canonical bytes.
struct LandBeamView {
    EntityId caster{}, victim{};
    std::uint64_t started{}; // the bolts start in this service: the first of a drain, a hack or a repair, a later one of Force lightning
    bool directed{};         // the attack form of a drain; false: the form of a command button
    AbilityKind kind{AbilityKind::drain_life};
    TypeId holder{};         // the type that authors the handler: the caster's own, or its team's for a hack and a repair
    std::uint64_t cast{}, finish{}; // the casting clip's first and end service; no finish: a drain, which plays no clip
    bool operator==(const LandBeamView&) const = default;
};

// LBS-02..04: a land base shield after the tick, ascending object ID. `up` is the raised dome, `upgraded` the owner's base shield
// cards when the state was last set. Presentation only, excluded from canonical bytes.
struct LandBaseShieldView {
    EntityId object{};
    PlayerId owner{};
    math::Vec3 position{};
    math::Fixed radius{};
    bool up{}, upgraded{};
    [[nodiscard]] bool covers(const math::Vec3& point) const noexcept;
    friend bool operator==(const LandBaseShieldView&, const LandBaseShieldView&) = default;
};

// HCB-46a: presentation only. The skirmish meter follows the held upgrade, while the
// button follows the last support service and cannot fire during a strike.
struct LandStrikeView {
    PlayerId player{};
    LandStrikeKind kind{LandStrikeKind::bombardment};
    bool charged{}, ready{};
    friend bool operator==(const LandStrikeView&, const LandStrikeView&) = default;
};

// WLAB-85: one moment of a land ability that starts a sound. Presentation only: excluded from canonical bytes, saves and replays.
struct LandAbilityCue {
    enum class Moment : std::uint8_t {
        activated,    // the handler starts on `object`, its caster: SFXEvent_Activate there, SFXEvent_Target_Affected on `target`
        succeeded,    // the bribe is paid
        refused,      // the bribe is not: too few credits, or no price
        contaminated, // the contamination appears at `position`. It is no session object, so `object` is empty
        summoned,     // the creature `object` appears
        lifted,       // the hold on the target `object` begins
        damaged,      // one damage step of that hold
        released,     // the hold ends and `object` lives. It lands one authored transition time later, unless it is lifted again
    };
    std::uint64_t tick{}; // the service; the first snapshot with the cue has completed tick + 1
    Moment moment{};
    AbilityKind kind{};   // none: the heroes' attack on a structure (WLAB-47)
    TypeId holder{};      // the type that authors the handler
    EntityId caster{}, object{}, target{};
    TypeId type{};        // of what sounds, and its owner
    PlayerId owner{};
    math::Vec3 position{}; // at the service: what sounds can be gone from the snapshot
    std::uint64_t visible_to{};
    friend bool operator==(const LandAbilityCue&, const LandAbilityCue&) = default;
};
// A snapshot lists the cues of this many services, oldest first, so a stalled frame misses none and the list stays short.
// A reader takes the cues whose tick is not below the completed tick it read last. A loaded battle starts with an empty list.
inline constexpr std::uint64_t land_cue_services = 5 * logical_frames_per_second;

// WLAB-56: the cast begins before the projectile is released. The simulation owns both legs.
struct LandSaberView {
    PlayerId owner{};
    math::Vec3 bearing{}, position{};
    bool released{}, returning{};
    friend bool operator==(const LandSaberView&, const LandSaberView&) = default;
};

// Timed land sounds and poses, derived from saved state. Presentation only.
struct LandAbilityRun {
    EntityId caster{};
    AbilityKind kind{};      // force_sight: while the map is shown; radioactive_contaminate: while the contamination lasts
    TypeId holder{};         // the type that authors the ability
    std::uint64_t started{}; // for the spray, which ends its authored time later and before the contamination
    std::optional<LandSaberView> saber{};
    friend bool operator==(const LandAbilityRun&, const LandAbilityRun&) = default;
};

// Presentation only, excluded from canonical bytes. One row per committed squad.
struct LandPassengerView {
    EntityId host{}, entrant{};
    TypeId type{};
    std::uint32_t slots{};
    // max_hull: the body's own maximum, its owner's difficulty and its bonuses included.
    struct Body { TypeId type{}; math::Fixed hull{}; math::Fixed max_hull{}; };
    std::vector<Body> bodies;
    PlayerId owner{};
};

// WJM-02. Presentation only, rebuilt from the compiled handlers on restore.
struct JammingEffect {
    EntityId owner{};
    std::uint32_t handler{};
    std::string particle{};
    friend bool operator==(const JammingEffect&, const JammingEffect&) = default;
};

class TacticalSnapshot final {
    friend struct checkpoint_detail::Access;
public:
    TacticalSnapshot(
        std::uint64_t completed_tick,
        std::vector<SnapshotPlayer> players,
        std::vector<TacticalInstance> instances,
        std::vector<Event> events,
        std::vector<CombatEvent> combat_events = {},
        SharedList<Projectile> projectiles = {},
        std::optional<BattleOutcome> outcome = std::nullopt,
        std::vector<SpinningCraft> spinning = {},
        std::vector<SquadronTarget> squadron_targets = {},
        SharedList<Squadron> squadrons = {},
        std::vector<EconomyView> economy = {},
        std::vector<PadView> pads = {},
        std::vector<PlayerQuit> quits = {},
        std::shared_ptr<const std::vector<BattleLoss>> losses = {},
        std::shared_ptr<const std::vector<BattleProduction>> productions = {},
        std::vector<std::pair<PlayerId, ManualPlayerClock>> manual_clocks = {},
        std::shared_ptr<const std::vector<BattleEconomyCue>> economy_cues = {},
        std::vector<AbilitySpawnState> ability_spawns = {},
        std::vector<RetreatView> retreat_views = {},
        std::vector<GarrisonTimerView> garrison_timers = {},
        std::vector<BeaconState> beacons = {},
        std::optional<BattleControllerPolicy> controllers = std::nullopt,
        std::vector<TswView> tsw_views = {},
        std::vector<SnapshotPredictedPath> predicted_paths = {},
        DebugUse debug_use = {},
        std::vector<LandPassengerView> passengers = {},
        std::vector<LandBeamView> land_beams = {},
        std::shared_ptr<const std::vector<LandAbilityCue>> land_cues = {},
        std::vector<LandAbilityRun> land_runs = {},
        SpaceMovementRules initial_movement = {}, SpaceMovementRules movement = {},
        std::vector<LandBaseShieldView> land_base_shields = {},
        std::vector<JammingEffect> jammers = {},
        std::shared_ptr<const CombatTable> stances = {},
        std::vector<LandStrikeView> land_strikes = {});
    // Only the two relation inputs are populated. Never serialized or hashed.
    [[nodiscard]] static std::shared_ptr<const CombatTable> publish_stances(
        const CombatTable& combat, const TacticalSnapshot* previous);
    [[nodiscard]] SnapshotRelations relations() const noexcept { return {players_, stances_.get()}; }
    [[nodiscard]] const SpaceMovementRules& initial_space_movement_rules() const noexcept { return initial_movement_; }
    [[nodiscard]] const SpaceMovementRules& space_movement_rules() const noexcept { return movement_; }

    [[nodiscard]] std::span<const LandPassengerView> land_passengers() const noexcept { return passengers_; }
    [[nodiscard]] std::span<const LandBeamView> land_beams() const noexcept { return land_beams_; }
    [[nodiscard]] std::span<const LandStrikeView> land_strikes() const noexcept { return land_strikes_; }
    // Empty in space and in a land battle without base shields.
    [[nodiscard]] std::span<const LandBaseShieldView> land_base_shields() const noexcept { return land_base_shields_; }
    [[nodiscard]] std::span<const LandAbilityCue> land_cues() const noexcept {
        return land_cues_ ? std::span<const LandAbilityCue>(*land_cues_) : std::span<const LandAbilityCue>{};
    }
    [[nodiscard]] std::span<const JammingEffect> jammers() const noexcept { return jammers_; }
    [[nodiscard]] std::span<const LandAbilityRun> land_runs() const noexcept { return land_runs_; }

    // DC-4 #8372: what the battle's debug commands amount to so far (count 0: a clean battle). Presentation only: not part
    // of canonical_bytes(), so it moves no snapshot hash.
    [[nodiscard]] const DebugUse& debug_use() const noexcept { return debug_use_; }

    // PL-01: absent unless loaded content opts in; excluded from canonical bytes/checkpoints.
    [[nodiscard]] std::span<const SnapshotPredictedPath> predicted_paths() const noexcept { return predicted_paths_; }
    [[nodiscard]] const PredictedPathHandle* predicted_path(EntityId entity) const noexcept;

    [[nodiscard]] const std::optional<BattleControllerPolicy>& controller_policy() const noexcept { return controllers_; }
    [[nodiscard]] std::span<const RetreatView> retreat_views() const noexcept { return retreat_views_; }
    // TSW-13: the super weapon objects' switch facts, ascending entity id. Presentation only: not part of canonical_bytes().
    [[nodiscard]] std::span<const TswView> tsw_views() const noexcept { return tsw_views_; }
    [[nodiscard]] std::uint64_t completed_tick() const noexcept;
    [[nodiscard]] std::span<const SnapshotPlayer> players() const noexcept;
    [[nodiscard]] std::span<const TacticalInstance> instances() const noexcept;
    [[nodiscard]] std::span<const Event> events() const noexcept;
    [[nodiscard]] std::span<const CombatEvent> combat_events() const noexcept;
    [[nodiscard]] std::span<const Projectile> projectiles() const noexcept;
    // The viewer also draws ability flights that have their own hit service.
    [[nodiscard]] std::span<const Projectile> render_projectiles() const noexcept {
        return with_sabers_.empty() ? projectiles() : std::span<const Projectile>{with_sabers_};
    }
    [[nodiscard]] std::span<const AbilitySpawnState> ability_spawns() const noexcept;
    // HCB-12c: only the observer's allies, including in unrevealed map regions.
    [[nodiscard]] std::vector<BeaconState> visible_beacons(PlayerId observer) const;
    [[nodiscard]] std::span<const GarrisonTimerView> garrison_timers() const noexcept;
    [[nodiscard]] const std::optional<BattleOutcome>& outcome() const noexcept;
    // Killed craft spinning away after the tick (#447), ascending ID.
    [[nodiscard]] std::span<const SpinningCraft> spinning() const noexcept;
    // #424: the squadrons with a target, ascending squadron ID. Presentation only: not part of
    // canonical_bytes(), so it moves no snapshot hash.
    [[nodiscard]] std::span<const SquadronTarget> squadron_targets() const noexcept;
    // #518: the live squadrons, ascending container ID: the setup's and those a spawner launched
    // since (FL-07). Presentation only, like squadron_targets(): not part of canonical_bytes().
    [[nodiscard]] std::span<const Squadron> squadrons() const noexcept;
    // #530: each economy player's credits, population, queues and pool, ascending player ID; empty
    // without economy rules. Presentation only: the state hash carries the economy.
    [[nodiscard]] std::span<const EconomyView> economy() const noexcept;
    [[nodiscard]] std::span<const PadView> pads() const noexcept;
    // WBF-48: durable intentional-quit status, ascending player ID, for results/scoring.
    [[nodiscard]] std::span<const PlayerQuit> quits() const noexcept;
    [[nodiscard]] std::span<const BattleLoss> losses() const noexcept;
    [[nodiscard]] std::span<const BattleProduction> productions() const noexcept;
    [[nodiscard]] std::span<const std::pair<PlayerId, ManualPlayerClock>> manual_clocks() const noexcept;
    [[nodiscard]] std::span<const BattleEconomyCue> economy_cues() const noexcept;
    // Ascending IDs of the instances `player` sees; empty for an unknown player.
    [[nodiscard]] std::vector<EntityId> visible_entities(PlayerId player) const;
    [[nodiscard]] std::vector<std::uint8_t> canonical_bytes() const;
    [[nodiscard]] std::string sha256() const;

private:
    SpaceMovementRules initial_movement_, movement_;
    DebugUse debug_use_;
    std::vector<SnapshotPredictedPath> predicted_paths_;
    std::vector<RetreatView> retreat_views_;
    std::vector<TswView> tsw_views_;
    std::uint64_t completed_tick_{};
    friend RejectReason planetary_special_fire_target_admission(const TacticalSnapshot&, EntityId, EntityId) noexcept;
    friend core::Result<std::optional<std::uint32_t>> manual_special_fire_admission(
        const TacticalSnapshot&, EntityId, EntityId, bool, const CombatTable*);
    std::shared_ptr<const CombatTable> stances_;
    std::vector<SnapshotPlayer> players_;
    std::vector<TacticalInstance> instances_;
    std::vector<Event> events_;
    std::vector<CombatEvent> combat_events_;
    SharedList<Projectile> projectiles_;
    std::vector<Projectile> with_sabers_;
    std::vector<AbilitySpawnState> ability_spawns_;
    std::vector<BeaconState> beacons_;
    std::optional<BattleControllerPolicy> controllers_;
    std::vector<GarrisonTimerView> garrison_timers_;
    std::vector<LandPassengerView> passengers_;
    std::vector<LandBeamView> land_beams_;
    std::shared_ptr<const std::vector<LandAbilityCue>> land_cues_;
    std::vector<LandAbilityRun> land_runs_;
    std::vector<LandBaseShieldView> land_base_shields_;
    std::vector<JammingEffect> jammers_;
    std::vector<LandStrikeView> land_strikes_;
    std::optional<BattleOutcome> outcome_;
    std::vector<SpinningCraft> spinning_;
    std::vector<SquadronTarget> squadron_targets_;
    SharedList<Squadron> squadrons_;
    std::vector<EconomyView> economy_;
    std::vector<PadView> pads_;
    std::vector<PlayerQuit> quits_;
    std::shared_ptr<const std::vector<BattleLoss>> losses_;
    std::shared_ptr<const std::vector<BattleProduction>> productions_;
    std::vector<std::pair<PlayerId, ManualPlayerClock>> manual_clocks_;
    std::shared_ptr<const std::vector<BattleEconomyCue>> economy_cues_;
};

} // namespace eawr::sim::tactical

namespace eawr::sim::tactical {
// WSW-13/16: planetary target admission is independent of permission, recharge,
// range and visibility. A non-allied neutral target is admitted by this route.
[[nodiscard]] RejectReason planetary_special_fire_target_admission(
    const TacticalSnapshot& snapshot, EntityId source, EntityId target) noexcept;
[[nodiscard]] RejectReason planetary_special_fire_target_admission(
    std::span<const SnapshotPlayer> players, const TacticalInstance& source, const TacticalInstance& target,
    const CombatTable* content = nullptr) noexcept;
// WSW-13/40: returns attack_hull for an admitted planetary target, or the first
// authored manual gun's hardpoint. Independent of player permission/HUD cooldown;
// require_gun_ready applies to the ordinary manual gun route only.
[[nodiscard]] core::Result<std::optional<std::uint32_t>> manual_special_fire_admission(
    const TacticalSnapshot& snapshot, EntityId source, EntityId target, bool require_gun_ready = true,
    const CombatTable* content = nullptr);
[[nodiscard]] core::Result<std::optional<std::uint32_t>> manual_special_fire_admission(
    std::span<const SnapshotPlayer> players, const TacticalInstance& source, const TacticalInstance& target,
    bool require_gun_ready = true, std::optional<std::uint32_t> hardpoint = std::nullopt,
    const CombatTable* content = nullptr);
}
