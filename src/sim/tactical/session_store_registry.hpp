#pragma once

#include "session_types.hpp"
#include "combat_internal.hpp"
#include "../../../third_party/entt/single_include/entt/entt.hpp"

namespace eawr::sim::tactical::session_detail {

// Ordered fragments preserve the session's original member lifetime order.
struct SessionStoreCollections {
    detail::CollectionTrees collection;        // #469: the candidate order of target scans
    detail::CollectionTrees projectile_collection; // DG-30: owned projectile-collidable history
    // The trees the last tick replaced, kept for their memory (never state, never encoded).
    detail::CollectionTrees collection_spare, projectile_collection_spare;
};

struct SessionStoreRegistry {
    entt::registry registry;
    std::map<EntityId, entt::entity> handles;
    // The tick's gather buffers keep their capacity from tick to tick (never state, never encoded): the tick
    // takes them in gather() and hands them back when it ends. Contents are rebuilt every tick.
    struct GatherScratch {
        std::vector<std::pair<EntityId, entt::entity>> handles;
        std::vector<std::pair<EntityId, math::Vec3>> starts;
        std::vector<std::optional<CraftView>> crafts;
        std::vector<LiveUnit> units; // the last tick's units: only their memory is used, by the next gather (#5902)
    };
    GatherScratch gather_scratch;
    // The collection-boxes phase's per-partition output and the concatenated lists (never state, never encoded): the
    // buffers keep their capacity from tick to tick, so the phase adds no per-tick allocations; contents are cleared
    // before each use.
    struct BoxScratch {
        struct Part {
            std::vector<detail::CollectionTrees::Member> members, collidables;
            std::vector<detail::CollectionTrees::Change> member_changes, collidable_changes;
            std::optional<core::Diagnostic> error;
        };
        std::array<Part, tick_partition_count> parts;
        std::vector<detail::CollectionTrees::Member> members, collidables;
        std::vector<detail::CollectionTrees::Change> member_changes, collidable_changes;
    };
    BoxScratch box_scratch;
    // The registry-commit phase's per-partition output (never state, never encoded): the fixed 64 index ranges of the
    // survivor vector each fill their own slot, and the ordered tail replays the structural ops of slots 0..63 in order.
    // Buffers keep their capacity from tick to tick; they hold only sparse ops, so they stay small.
    struct CommitPartition {
        struct Op {
            entt::entity handle{entt::null}; // null: the unit has no entity yet
            std::uint32_t index{};           // position in the survivor vector
            std::uint32_t mask{};            // components whose presence differs, plus a bit for a new entity
        };
        std::vector<Op> ops;
        std::vector<std::pair<std::size_t, std::size_t>> ownership; // (before, after) key slots of a changed identity
        std::uint64_t writes{};
        bool waypoints{};
    };
    std::array<CommitPartition, tick_partition_count> commit_scratch;
    // Per-tick canonical encoding scratch (never state, never encoded): keeps LiveUnit and
    // per-partition byte vector capacities across ticks so space sessions avoid per-tick
    // allocations in canonical-records, matching land->unit_parts.
    struct CanonicalScratch {
        std::vector<std::pair<EntityId, entt::entity>> order;
        std::vector<LiveUnit> units;
        std::array<std::vector<std::uint8_t>, tick_partition_count> unit_parts;
        std::array<std::vector<std::uint8_t>, tick_partition_count> crafts;
        std::array<std::vector<std::uint8_t>, tick_partition_count> minds;
        std::array<std::vector<std::uint8_t>, tick_partition_count> projectiles;
        std::array<std::vector<std::uint8_t>, tick_partition_count> abilities;
        std::array<std::vector<std::uint8_t>, tick_partition_count> trees;
        std::array<std::vector<std::uint8_t>, tick_partition_count> projectile_trees;
    };
    mutable CanonicalScratch canonical_scratch;
    // Per-tick targets() scratch (never state, never encoded): reuses vector capacities across ticks
    // to eliminate per-tick heap allocations in squadron/weapon targeting.
    struct TargetsScratch {
        struct WeaponTargetInput {
            bool present{};
            EntityId attack_target{};
            std::uint32_t attack_hardpoint{no_hardpoint};
            bool direct{};
        };
        struct SquadronSlot {
            EntityId container{};
            const SquadronFrame* frame{};
            const LiveUnit* container_unit{};
            const detail::CombatUnit* container_view{};
            bool arriving{};
            std::vector<CombatState*> member_states;
            std::vector<std::size_t> member_indices;
            std::vector<const DurabilityState*> team_records;
        };
        struct TeamSearch {
            bool enabled{};
            bool player_attack{};
            bool approach{};
            EntityId target{};
            std::uint32_t target_hardpoint{no_hardpoint};
            EntityId destination{};
            detail::FormationAttackContext formation;
            math::Fixed divert{};
            math::Vec3 anchor{};
        };
        struct MemberSearch {
            bool present{};
            bool searched{};
            struct PriorTarget {
                EntityId attack_target{};
                bool direct{};
                std::uint32_t attack_hardpoint{no_hardpoint};
            } before;
            TeamSearch team;
            detail::TargetScan scanned;
            void due(const TeamSearch& inputs, const CombatState& own) {
                before = {own.attack_target, own.direct, own.attack_hardpoint};
                team = inputs;
                searched = false;
            }
            [[nodiscard]] bool stale(const CombatState& own, const EntityId destination) const {
                return own.attack_target != before.attack_target || own.direct != before.direct
                    || own.attack_hardpoint != before.attack_hardpoint || team.destination != destination;
            }
        };
        std::vector<MemberSearch> scans;
        std::vector<WeaponTargetInput> weapon_inputs;
        std::vector<bool> weapon_idle;
        std::vector<SquadronSlot> squadron_slots;
        std::vector<SquadronState*> slot_states;
        std::vector<std::uint32_t> unit_squadron_slot;
        std::vector<std::size_t> scan_indices;
        std::vector<std::optional<detail::CombatStep>> combat_steps;
        std::vector<std::optional<core::Diagnostic>> combat_errors;
    };
    TargetsScratch targets_scratch;
};

} // namespace eawr::sim::tactical::session_detail
