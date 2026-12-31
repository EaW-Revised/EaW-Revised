#pragma once

// WGA-01: the shared AI engine reads a completed barrier through a mode host.
// Economy/event records retain the existing value schema; no session or snapshot
// is exposed. A host without a capability supplies empty records or rejects it.
#include "ai_data.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/sim/tactical/object_turn.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/tactical/tsw.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/combat.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <set>
#include <utility>

namespace eawr::script::foc::detail {
namespace tactical = sim::tactical;
namespace math = sim::math;
using numeric::LuaNumber;

// ---- The completed tick as the bindings read it -------------------------------------------

// TSW-02/04: the tactical super weapon behaviour of one object, as the completed tick left it. Present on every object
// whose type carries the behaviour; `active` is false when the battle has no TSW setup for it (the behaviour is inert,
// so it is never ready and never fires). `gate_open` is the gate of both requests (TSW-04) at that tick.
struct TswView {
    bool active{};
    tactical::TswPhase phase{tactical::TswPhase::idle};
    bool gate_open{};
};

struct ViewUnit {
    sim::EntityId id{};
    tactical::TypeId type{};
    tactical::PlayerId owner{};
    tactical::TeamId team{};
    math::Vec3 position{};
    math::Quat rotation{math::identity_quat()};
    std::optional<math::Fixed> hull;     // durability hull and maximum, when it has any
    std::optional<math::Fixed> max_hull;
    std::optional<math::Fixed> max_shields;
    std::uint64_t visible_to{};          // snapshot player bits
    sim::EntityId attack_target{};       // weapon target: combat eligibility and in-range events
    sim::EntityId formation_target{};    // commanded formation target: Lua object queries
    bool moving{};                       // a planned path or turn
    bool formation_moving{};             // formation point travel for Lua order queries
    bool escort_underway{};              // FH-23b: an escort or guard not yet on station (no idle cell held)
    bool combat_cell{};                  // PL-21: the squadron records a combat (dogfight) cell
    tactical::OrderKind order{tactical::OrderKind::none};
    sim::EntityId order_target{};
    std::uint64_t order_issued{};        // the tick the current order was issued: names the order a lock holds (WTA-24)
    bool ai_excluded{};                  // TL-08: Prevent_AI_Usage(true); the AI's unit selection skips it
    bool container{};                    // a squadron's team container
    bool craft{};                        // a squadron member
    // #449 perception inputs.
    LuaNumber health{LuaNumber(1)};      // hull over maximum, 1 without durability
    LuaNumber shield{};                  // shield over maximum, 0 without shields
    bool engines_online{true};
    bool in_tractor_beam{};              // WHE-27: a tractor beam holds the object
    bool ion_stunned{};                  // IS-03: an ion stun is running on the object
    std::vector<bool> hardpoint_destroyed; // HardPoints order
    std::vector<std::pair<math::Fixed, math::Fixed>> hardpoint_health; // health and current maximum, HardPoints order (FH-23, PE-38)
    // WTA-30, WTA-32 (#733): a DAMAGE_TRACKING unit's rate of damage taken per second (WCC-82)
    // and its estimated time to death (WCC-15; none: never). Zero and none without tracking.
    math::Fixed damage_rate{};
    std::optional<math::Fixed> time_till_dead;
    bool damage_tracking{};              // DT-01: only a DAMAGE_TRACKING unit keeps a threat record
    sim::EntityId squadron{};            // a craft's team container
    std::vector<sim::EntityId> members;  // a container's live craft
    // WHE-SQ-02: a team holds other objects; a lone flyer is its own flight group's only member, so it is not one.
    [[nodiscard]] bool is_team() const { return container && std::find(members.begin(), members.end(), id) == members.end(); }
    std::optional<std::array<math::Vec3, 2>> proximity_bounds; // post-movement collection box in an object turn
    std::vector<tactical::AbilityStatus> abilities; // #76: the snapshot's (none on a container)
    tactical::TypeId purchase_type{}; // SAE-11/WHE-49: logical identity; combat still reads type
    std::uint64_t purchase_token{}; // SAE-11: distinguish concurrent arrivals of the same type
    std::optional<tactical::TacticalInstance::PlanetaryWeaponView> planetary_weapon;
    bool order_locked{}; // an active ability holds the unit in place: it refuses script orders (TL-28)
    bool can_move{}; // completed SPACE formation eligibility, including active movement locks
    sim::EntityId script_object_id{}; // SSU-05: hidden object's physical allocation, separate from its Lua reference
    std::optional<TswView> tsw; // TSW-02: only on an object whose type has the tactical super weapon behaviour
    // TL-17: the exit point of the object's hyperspace arrival while it is arriving (completed views only). Get_Position
    // answers it after the caller's own Cancel_Hyperspace in the same turn, since the original cancel acts at once.
    std::optional<math::Vec3> arrival_exit;
    sim::EntityId carrier{}; // a carried passenger's transport (WorldView::passengers); zero for every other row
    sim::EntityId company{}; // a carried company's member: that company; zero for an object the transport carries itself
    bool garrisoned{}; // FH-26: a land squad inside a garrison host (its carrier); false for its members and every other row
    std::uint32_t carried_order{}; // a passenger's place in its transport's (or company's) list, first taken in first
};

struct ViewPlayer {
    tactical::PlayerId id{};
    tactical::TeamId team{};
    std::size_t snapshot_index{};
    std::optional<math::Fixed> turn_credits{}; // SOS-T1: immutable staged balance only in a turn view
    std::uint32_t turn_tech_level{}; // SOS-T1: the tick-start tech level, set with turn_credits
};

struct WorldView {
    std::uint64_t tick{};
    std::vector<ViewUnit> units; // ascending ID
    std::vector<ViewPlayer> players; // ascending ID
    std::vector<tactical::CaptureCandidate> capture_candidates; // prepared with the unit rows
    std::size_t script_objects{}; // SSU-03: appended hidden rows; physical high IDs are not a classification.
    // The script references of units a direct creation made, ascending, with the unit's physical ID. Rebuilt with the
    // completed view: a creation lands in the ordered commit, not before.
    std::vector<std::pair<std::uint64_t, sim::EntityId>> script_references;
    // The same pairs keyed by the physical ID, ascending: the reference a script knows a created unit by.
    std::vector<std::pair<sim::EntityId, std::uint64_t>> physical_references;
    // BHR-01: the map's hint objects as hidden rows, ascending by ID inside the hint-object namespace. They are not in
    // `units` (no scan, selection or enemy query sees them); only a lookup by reference reaches them. Shared across
    // views, immutable.
    std::shared_ptr<const std::vector<ViewUnit>> hint_rows;
    // The passengers the battle's transports carry (a hero company's member, its company), ascending ID. They take their
    // transport's owner and visibility, and it is their parent object; their position is where they were taken in (EX-63).
    // They are not battle objects either.
    std::vector<ViewUnit> passengers;

    [[nodiscard]] const ViewUnit* hint_row(sim::EntityId id) const {
        if (!hint_rows) return nullptr;
        const auto found = std::lower_bound(hint_rows->begin(), hint_rows->end(), id,
            [](const ViewUnit& unit, sim::EntityId key) { return unit.id < key; });
        return found != hint_rows->end() && found->id == id ? &*found : nullptr;
    }
    [[nodiscard]] const ViewUnit* find(sim::EntityId id) const {
        const auto found = std::lower_bound(units.begin(), units.end(), id,
            [](const ViewUnit& unit, sim::EntityId key) { return unit.id < key; });
        if (found != units.end() && found->id == id) return &*found;
        const auto reference = std::lower_bound(script_references.begin(), script_references.end(), id,
            [](const auto& row, sim::EntityId key) { return row.first < key; });
        if (reference == script_references.end() || reference->first != id) {
            const auto passenger = std::lower_bound(passengers.begin(), passengers.end(), id,
                [](const ViewUnit& unit, sim::EntityId key) { return unit.id < key; });
            if (passenger != passengers.end() && passenger->id == id) return &*passenger;
            return hint_row(id);
        }
        const auto physical = std::lower_bound(units.begin(), units.end(), reference->second,
            [](const ViewUnit& unit, sim::EntityId key) { return unit.id < key; });
        return physical != units.end() && physical->id == reference->second ? &*physical : nullptr;
    }
    // The battle's own ID of the object a script handle names: a created unit's reference gives its unit, any other ID is its own.
    [[nodiscard]] sim::EntityId physical_of(sim::EntityId id) const {
        const auto found = std::lower_bound(script_references.begin(), script_references.end(), id,
            [](const auto& row, sim::EntityId key) { return row.first < key; });
        return found != script_references.end() && found->first == id ? found->second : id;
    }
    [[nodiscard]] std::optional<std::uint64_t> reference_of(sim::EntityId id) const {
        const auto found = std::lower_bound(physical_references.begin(), physical_references.end(), id,
            [](const auto& row, sim::EntityId key) { return row.first < key; });
        if (found == physical_references.end() || found->first != id) return std::nullopt;
        return found->second;
    }
    [[nodiscard]] const ViewPlayer* player(tactical::PlayerId id) const {
        for (const ViewPlayer& entry : players) {
            if (entry.id == id) return &entry;
        }
        return nullptr;
    }
};

// FH-23: a team object has no health of its own; its health share is its live members' average, 0 with none left.
inline LuaNumber team_health(const WorldView& view, const ViewUnit& team) {
    LuaNumber total(0);
    std::int64_t count = 0;
    for (const sim::EntityId id : team.members)
        if (const ViewUnit* member = view.find(id)) { total += member->health; ++count; }
    return count == 0 ? LuaNumber(0) : total / LuaNumber(count);
}

// FH-23, PL-21, PL-30: every reader of a team object's health share (the free store's low-health threshold, plan and
// TaskForce power, perception) reads its members' average, as the original's health query does for a team.
inline void apply_team_health(WorldView& view) {
    for (ViewUnit& unit : view.units)
        if (unit.is_team()) unit.health = team_health(view, unit);
}

// WNO-11/13: forced object queries consume requester-specific raw fog, including AI.
// WNO-45: an object whose type fog never hides is never fogged.
inline bool object_fogged(const WorldView& view, const ViewUnit& unit, tactical::PlayerId player, bool never_fogged) {
    if (never_fogged) return false;
    const ViewPlayer* viewer = view.player(player);
    return viewer == nullptr || viewer->snapshot_index >= 64 ||
        (unit.visible_to & (std::uint64_t{1} << viewer->snapshot_index)) == 0;
}

} // namespace eawr::script::foc::detail

namespace eawr::script::foc::ai {
class Engine;
struct Context;
struct Target;
struct PlayerAi;

struct ReinforcementResult {
    std::uint32_t next_attempt{};
    std::uint32_t candidates{};
    std::uint64_t nanoseconds{};
};

class World {
public:
    virtual ~World() = default;
    [[nodiscard]] virtual std::shared_ptr<const detail::WorldView> view() const = 0;
    [[nodiscard]] virtual bool available() const noexcept = 0;
    [[nodiscard]] virtual std::uint64_t completed_tick() const noexcept = 0;
    [[nodiscard]] virtual std::optional<Real> perception(const Engine&, const Equation&, const Context&, AiRandom&) const = 0;
    [[nodiscard]] virtual Context goal_context(const PlayerAi&, const Target*) const = 0;
    [[nodiscard]] virtual bool target_matches(sim::tactical::PlayerId, const std::set<std::string>&, const Target*) const = 0;
    [[nodiscard]] virtual std::vector<Target> targets(const Engine&, const PlayerAi&) const = 0;
    [[nodiscard]] virtual std::vector<Target> new_targets(const Engine&) const = 0;
    [[nodiscard]] virtual bool target_alive(const Target&) const = 0;
    [[nodiscard]] virtual std::string_view goal_mode() const noexcept = 0;
    // WGS-P10: whether a human controls the faction now; nothing where the setup decides.
    [[nodiscard]] virtual std::optional<bool> human_controls(sim::tactical::PlayerId) const { return std::nullopt; }
    // The type Lua's Get_Type wraps for a live object whose view row has type `shown`. A battle shows an object as what it is; the
    // galaxy shows a company as its transport, and the script still gets the company (WGA-312).
    [[nodiscard]] virtual sim::tactical::TypeId script_type(sim::EntityId, sim::tactical::TypeId shown) const { return shown; }
    [[nodiscard]] virtual std::span<const sim::tactical::Player> players() const noexcept = 0;
    [[nodiscard]] virtual const sim::tactical::EconomyRules& economy() const noexcept = 0;
    [[nodiscard]] virtual const sim::tactical::EconomyView* account(sim::tactical::PlayerId) const = 0;
    [[nodiscard]] virtual const std::map<sim::EntityId, sim::tactical::PadState>& pads() const noexcept = 0;
    [[nodiscard]] virtual bool arriving(sim::EntityId) const = 0;
    [[nodiscard]] virtual bool build_allowed(sim::tactical::PlayerId, sim::EntityId, sim::tactical::TypeId) const = 0;
    [[nodiscard]] virtual const sim::tactical::BuildOption* build_option(sim::tactical::PlayerId, sim::EntityId, sim::tactical::TypeId) const = 0;
    [[nodiscard]] virtual sim::tactical::ProductionCounts production_counts(sim::tactical::PlayerId, sim::tactical::TypeId) const = 0;
    [[nodiscard]] virtual bool construction_allowed(sim::tactical::PlayerId, sim::EntityId) const = 0;
    [[nodiscard]] virtual bool constructing_for(sim::EntityId, sim::tactical::PlayerId) const = 0;
    [[nodiscard]] virtual sim::EntityId next_entity_id() const noexcept = 0;
    [[nodiscard]] virtual std::optional<ReinforcementResult> reinforcement_search_result(sim::tactical::PlayerId, std::uint64_t) const = 0;
    [[nodiscard]] virtual std::span<const sim::tactical::Event> events() const noexcept = 0;
    [[nodiscard]] virtual std::span<const sim::tactical::CombatEvent> combat_events() const noexcept = 0;
};
} // namespace eawr::script::foc::ai
