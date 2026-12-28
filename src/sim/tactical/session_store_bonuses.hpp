#pragma once

#include "session_types.hpp"

#include <compare>

namespace eawr::sim::tactical::session_detail {

// Ordered fragments preserve the session's original member lifetime order.
struct SessionStoreBonuses {
    // WPR-51: component-wise largest per stacking category, then sum distinct categories.
    using OwnershipKey = std::pair<PlayerId, TypeId>;
    std::vector<OwnershipKey> ownership_keys;
    std::vector<std::uint64_t> ownership_counts;
    std::vector<std::uint64_t> committed_ownership_counts;
    std::vector<std::uint32_t> ownership_slots; // count_owned scratch: one key slot per unit, workers write disjoint entries
    std::vector<std::uint32_t> bonus_categories;
    std::vector<CombatBonuses> bonus_profiles;
    std::vector<CombatBonuses> committed_bonus_profiles;
    std::vector<CombatBonuses> bonus_parts;
    std::vector<IncomeCategory> income_category_parts;
    struct CommandSource {
        EntityId id{}, host{};
        std::size_t profile{};
        std::vector<EntityId> targets;
        friend bool operator==(const CommandSource&, const CommandSource&) = default;
    };
    // WBR-04: the entries a reversed ability left when it ended, by its identity and the owner it ended under. They outlive the
    // source and never expire; only the same ability running again takes them away.
    struct LastingModifier {
        EntityId source{};
        std::size_t profile{};
        PlayerId owner{};
        friend auto operator<=>(const LastingModifier&, const LastingModifier&) = default;
    };
    struct CommandLedger {
        std::vector<CommandSource> sources;
        std::map<EntityId, std::vector<std::size_t>> recipients;
        std::map<PlayerId, std::vector<std::pair<std::uint32_t, math::Fixed>>> battlefield_defence;
        std::vector<std::pair<PlayerId, math::Fixed>> reveal_multipliers;
        // WBR-02/03: the other source-owned player ledgers. Stealth duration keeps its category winners (the cloak
        // switch-on merges them with held upgrades); capture time is the floored sum of its winners per player;
        // a player is in the special-weapon list while any live source enables it.
        std::map<PlayerId, std::vector<std::pair<std::uint32_t, math::Fixed>>> stealth_categories;
        std::vector<std::pair<PlayerId, math::Fixed>> capture_adjustments;
        std::vector<PlayerId> special_weapon_players;
        std::vector<LastingModifier> lasting; // sorted, one row per source and profile
    };
    CommandLedger command_ledger;
    // WGT-50: last multiplier consumed by fog, indexed by bounded setup player order.
    std::array<math::Fixed, max_players> last_fog_multipliers{};
    bool fog_modifiers_dirty{}; // derived event hint; no checkpoint field
};

} // namespace eawr::sim::tactical::session_detail
