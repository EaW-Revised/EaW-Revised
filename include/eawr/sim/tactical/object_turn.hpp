#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/sim/tactical/instance.hpp"

#include <array>
#include "eawr/sim/world.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace eawr::sim::tactical {

// The object turn (#3644, docs/simulation.md "Phase map"): the point inside tactical tick t where an
// object's own script runs in its turn, after the ability service has closed the damage-rate window
// and the special-ability handlers have run, and before tracking, late impacts and the commands. A
// provider (the object-script host) is installed with TacticalSession::set_object_turn_service. With
// none installed the tick is unchanged.

// One unit as the turn sees it: an immutable copy staged at the seam, in ascending unit ID.
struct ObjectTurnRow {
    UnitState state;                 // position after this tick's movement, the order, owner
    bool has_durability{};
    math::Fixed hull{};              // after the early impacts, before the late ones
    math::Fixed shields{};
    math::Fixed damage_rate{};       // the window rate as closed this tick when t is a close tick
    std::vector<AbilitySlot> slots;  // after this tick's expiry and recharge; empty without abilities
    EntityId squadron_parent{};      // the squadron container of a craft, else zero
    TacticalInstance published;     // the same projection used at a completed barrier
    std::optional<math::Fixed> time_till_dead;
    bool damage_tracking{};          // the type has DAMAGE_TRACKING (DT-01)
    EntityId attack_target{}, formation_target{};
    bool moving{}, formation_moving{}, container{}, arriving{};
    bool escort_underway{}; // FH-23b: an escort or guard not yet holding its idle cell at the unit
    bool combat_cell{};     // PL-21: the squadron records a combat (dogfight) cell
    std::vector<EntityId> members;
    std::optional<std::array<math::Vec3, 2>> proximity_bounds;
    friend bool operator==(const ObjectTurnRow&, const ObjectTurnRow&) = default;
};

// SOS-T1: immutable current-tick wallet projection, in ascending player order.
struct ObjectTurnWallet {
    PlayerId player{};
    math::Fixed credits{};
    std::uint32_t tech_level{};
    friend bool operator==(const ObjectTurnWallet&, const ObjectTurnWallet&) = default;
};

struct ObjectTurnView {
    std::uint64_t tick{};
    std::span<const ObjectTurnRow> rows;
    std::span<const ObjectTurnWallet> wallets{};
};

// One ability use an object script asked for: `unit` holds the ability and `sequence` orders the
// uses of one unit within the turn. The world applies the uses of tick t at the seam in ascending
// (unit, sequence) order, through the same activation paths the ability commands use.
struct ObjectTurnUse {
    EntityId unit{};
    std::uint64_t sequence{};
    AbilityKind ability{AbilityKind::none};
    AbilityAction action{AbilityAction::activate};
    EntityId target{};
    std::optional<math::Vec3> position{};
    friend bool operator==(const ObjectTurnUse&, const ObjectTurnUse&) = default;
};

inline constexpr auto object_turn_reset_all_counters = static_cast<AbilityAction>(5);
// SOS-T1: an object script's Give_Money debit. `unit` is the scripting object, `target` the paying player's ID and
// `position.x` the positive amount; it leaves the wallet after that tick's commands, floored at zero (WGA-100).
inline constexpr auto object_turn_credit_debit = static_cast<AbilityAction>(6);

[[nodiscard]] constexpr bool valid_object_turn_use(const ObjectTurnUse& use) noexcept {
    if (use.unit == invalid_entity_id) return false;
    if (use.action == object_turn_reset_all_counters)
        return use.ability == AbilityKind::none && use.target == invalid_entity_id && !use.position;
    if (use.action == object_turn_credit_debit)
        return use.ability == AbilityKind::none && use.target <= std::numeric_limits<PlayerId>::max() && use.position
            && use.position->x.raw() > 0 && use.position->y.raw() == 0 && use.position->z.raw() == 0;
    return use.ability != AbilityKind::none
        && (static_cast<std::uint8_t>(use.ability) <= static_cast<std::uint8_t>(AbilityKind::lucky_shot)
            || use.ability == AbilityKind::spread_out) // AB-72
        && static_cast<std::uint8_t>(use.action) >= static_cast<std::uint8_t>(AbilityAction::activate)
        && static_cast<std::uint8_t>(use.action) <= static_cast<std::uint8_t>(AbilityAction::autofire_off);
}

// The replay form of a use: the tick that applied it. Replays carry them in strictly increasing
// (tick, unit, sequence) order, so a replay without a provider applies the same uses at the same seam.
struct ObjectTurnRecord {
    std::uint64_t tick{};
    ObjectTurnUse use;
    friend bool operator==(const ObjectTurnRecord&, const ObjectTurnRecord&) = default;
};

// What the seam did with one use, reported on TacticalTick (diagnostics, never hashed).
struct ObjectTurnOutcome {
    EntityId unit{};
    std::uint64_t sequence{};
    AbilityKind ability{AbilityKind::none};
    AbilityAction action{AbilityAction::activate};
    RejectReason reason{RejectReason::none}; // none: applied; a refused gate names its reason
    friend bool operator==(const ObjectTurnOutcome&, const ObjectTurnOutcome&) = default;
};

// Ordinary command handlers not yet admitted at this seam must diagnose at
// the Lua boundary, rather than silently consume a ready ability request.
[[nodiscard]] bool object_turn_supports(AbilityKind kind) noexcept;

// The provider. The session calls it from the stepping thread inside step():
// - `due(tick)` is cheap and answered from the provider's own precomputed due set; the session
//   builds the rows only for a tick it reports due;
// - `run` reads the immutable view and returns the uses, in any order (the world sorts them by
//   (unit, sequence) and rejects a repeated key). It may use the executor for its own partitioned
//   phases. Every public TacticalSession mutator fails while either call runs.
// The provider's state is not rolled back when a later phase of the same step fails: the session's
// tick is atomic, the provider's turn is not, so a caller discards or restores both after a failed step.
class ObjectTurnService {
public:
    virtual ~ObjectTurnService() = default;
    [[nodiscard]] virtual bool due(std::uint64_t tick) = 0;
    [[nodiscard]] virtual core::Result<std::vector<ObjectTurnUse>> run(
        const PartitionExecutor& executor, const ObjectTurnView& view) = 0;
};

} // namespace eawr::sim::tactical
