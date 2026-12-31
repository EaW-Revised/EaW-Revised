#pragma once

#include "eawr/sim/tactical/session.hpp"

namespace eawr::sim::tactical::session_detail {

struct StableId {
    EntityId value{};
};

// WU-37: presence retains the object's garrison birth mark through gather and commit.
struct GarrisonUnit { bool value{true}; };

// TL-03: presence retains the object's Lua Make_Invulnerable flag through gather and commit.
struct ScriptInvulnerable { bool value{true}; };

// Lua Prevent_All_Fire flag: presence retains it through gather and commit.
struct HoldFire { bool value{true}; };

struct SuspendedLocomotor { bool value{true}; };

// Lua Hide / Set_Selectable flags: presence retains them through gather and commit.
struct ScriptView { ScriptViewState value; };

struct Identity {
    TypeId type_id{};
    PlayerId owner{};
    TypeId purchase_type{};
    std::uint64_t purchase_token{};
    EntityId barrage_source{};
    bool garrison_enabled{true};
    SeatId controller_seat{};
    UnitControl control{UnitControl::none};
};

// WHE-06/07: sparse carried identities survive ECS gather and ordered commit.
struct CarriedHeroes {
    std::vector<CarriedObject> value;
};

struct Placement {
    math::Vec3 position{};
    math::Quat rotation{};
};

// WWP-51: translations at the two preceding logical frames; no model-cache state.
struct PositionHistory {
    math::Vec3 previous{}, before_previous{};
    friend bool operator==(const PositionHistory&, const PositionHistory&) = default;
};
struct PositionHistoryComponent { PositionHistory value; };

struct CurrentOrder {
    Order value{};
};

struct Waypoint {
    MovePayload move;
    CommandKey key;
    bool repeat{};
    friend bool operator==(const Waypoint&, const Waypoint&) = default;
};

// Values 0 and 1 retain the prior one-byte checkpoint representation.
// `flying`: the passing turn has landed; a repeated order must keep its pass (DEV-66).
enum class FleetPacing : std::uint8_t { none, normal, passing, flying };
[[nodiscard]] constexpr bool awaits_pacing(const FleetPacing pacing) {
    return pacing == FleetPacing::normal || pacing == FleetPacing::passing;
}

// HCB-58/59: chronological destinations, including the current queued leg while active.
struct WaypointRoute {
    // HCB-59: retained coordinator identity also exists without queued points.
    std::optional<CommandKey> coordinator;
    std::vector<Waypoint> points;
    bool active{};
    // DEV-66. Offset in the fleet's own axes, independent of how far this ship has turned.
    std::optional<CommandKey> fleet{};
    math::Vec2 fleet_offset{};
    math::Fixed fleet_heading{};
    FleetPacing fleet_pacing{}; // latched until the shared landing; `flying` until the next order
    friend bool operator==(const WaypointRoute&, const WaypointRoute&) = default;
};
struct Waypoints {
    WaypointRoute value;
};

// Present only on units whose type has a durability profile.
struct Health {
    DurabilityState value;
};

// Present only on units whose type has a motion profile (#70).
struct Motion {
    MotionState value;
    math::Fixed speed{};
    math::Fixed roll{}; // degrees about the forward axis (#351, BK-01)
};

// Present only on units whose type has a combat profile (#73).
struct Combat {
    CombatState value;
};

// A ship of a group move that plans later (#344, FM-08, FM-10), or whose search runs in slices
// (`sliced`, PC-08, #520): at `frame` it plans towards `destination` with at most `max_speed`
// (a sliced search's plan lands then); until then it keeps its current plan, predicted as
// holding where that plan puts it at `frame`. Waiting ships due in one frame plan in the order
// of their command, then `rank` (the group's planning order).
struct FormationWait {
    std::uint64_t frame{};
    math::Vec3 destination{};
    math::Fixed max_speed{};
    CommandKey order{};
    std::uint32_t rank{};
    bool sliced{};
    // FC-68/FD-64: an exhausted search retains this leg until a strict two-second retry.
    std::optional<std::uint64_t> failure_frame{};
    friend bool operator==(const FormationWait&, const FormationWait&) = default;
};

// Present only on waiting group members.
struct Waiting {
    FormationWait value;
};

// Present only on units whose type has abilities (#76).
struct Abilities {
    AbilityState value;
};

// An attack, attack-move or guard order's last approach mapping (#452, OR-05 to OR-07): the
// frame its target prediction is for. Present only after a mapping planned an approach.
struct Approach {
    std::uint64_t prediction_frame{};
    friend bool operator==(const Approach&, const Approach&) = default;
};

struct Approaching {
    Approach value;
};

// WMV-10, WMV-13 (#719): where the owner last saw the unit an order on a unit (attack,
// attack-move, guard) names. Kept every frame the owner sees that unit, while the order stands.
// `offset` is the ordered unit's own place from that unit, set by each mapping (OR-05): the
// approach slot, or where the unit stands when the order finds it in range.
struct Sighting {
    EntityId target{};
    math::Vec3 point{};
    math::Vec3 offset{};
    friend bool operator==(const Sighting&, const Sighting&) = default;
};

struct Sighted {
    Sighting value;
};

// Present only on ion-stunned units (#561, IS-03), until the stun is serviced away.
struct IonStunned {
    IonStunState value;
};

struct CorruptedSystems { CorruptSystemsState value; };

// WR-41: authored defense duration may extend beyond locomotion release.
struct ArrivalVulnerability {
    std::uint64_t until;
};

struct UpgradeModifiers {
    CombatBonuses bonuses{};
    std::optional<DurabilityProfile> health{};
};

struct AsteroidContact {
    std::uint64_t value{};
};

struct NebulaContact {
    std::optional<std::uint64_t> frame{};
    bool present{};
    friend bool operator==(const NebulaContact&, const NebulaContact&) = default;
};
struct NebulaState { NebulaContact value; };

} // namespace eawr::sim::tactical::session_detail
