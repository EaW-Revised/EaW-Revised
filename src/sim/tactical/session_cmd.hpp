#pragma once

#include "eawr/sim/tactical/damage.hpp"

#include "session_tick.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace eawr::sim::tactical::session_detail {

// ADR-020: additional source authority, independent of each opcode's owner/target
// rules. In particular, an allied shared station and a repair payer retain their
// existing admission. Zero never gives a mobile source shared control.
[[nodiscard]] inline RejectReason controller_admission(const TacticalSetup& setup,
    const PlayerCommand& command, const UnitState& source, const bool shared_exception = false) {
    if (!setup.controllers || command.origin == CommandOrigin::engine) return RejectReason::none;
    const auto& seats = setup.controllers->seats;
    const auto seat = std::lower_bound(seats.begin(), seats.end(), command.issuing_seat,
        [](const auto& row, const auto id) { return row.seat < id; });
    if (command.origin != CommandOrigin::seat || seat == seats.end() || seat->seat != command.issuing_seat
        || !seat->active || seat->player != command.key.player_id)
        return RejectReason::unit_not_controlled;
    if (source.control == UnitControl::shared_structure) return RejectReason::none;
    if (source.control == UnitControl::none && shared_exception
        && std::none_of(setup.controllers->factions.begin(), setup.controllers->factions.end(),
            [&](const auto& faction) { return faction.player == source.owner; })) return RejectReason::none;
    return source.control == UnitControl::mobile && source.owner == command.key.player_id
        && source.controller_seat == command.issuing_seat ? RejectReason::none : RejectReason::unit_not_controlled;
}

// Private handler for admitted orders, called only by commands() in its existing
// serial unit loop. Reference wrappers borrow callbacks without allocating or
// extending their lifetimes; lane planning remains owned by commands().
struct Tick::CommandOrders final {
    Tick& owner;
    std::function<core::Result<RejectReason>(EntityId, const AbilityPayload&)> apply_ability;
    std::function<core::Result<void>(EntityId, const LiveUnit&, std::size_t, std::optional<std::uint64_t>)> submit;
    std::function<core::Result<void>(std::size_t, CollisionWorld&)> world_for;
    std::function<core::Result<void>(EntityId, LiveUnit&, const Impl::ApproachPlan&)> plan_approach;
    std::function<std::optional<std::pair<EntityId, core::Diagnostic>>()> plan_pending;
    std::function<bool()> pending_empty;
    std::function<core::Result<void>(EntityId, const core::Diagnostic&)> unit_failure;

    core::Result<void> apply(const PlayerCommand& command, const std::vector<EntityId>& selected_units,
        EntityId unit_id, LiveUnit& live, EntityId approach, bool waypoint_resume,
        bool attack_assignment_allowed, std::vector<EntityId>& group,
        std::vector<EntityId>& squadron_group) const;
};

// Economy and ability transactions run only at their original ordered command
// sites. Callback wrappers borrow phase-local storage, as CommandOrders does.
struct Tick::CommandHandlers final {
    Tick& phase;
    std::function<core::Result<void>(EntityId)> replan;
    std::function<core::Result<void>(EntityId, const LiveUnit&, std::size_t, std::optional<std::uint64_t>)> submit;
    std::function<core::Result<void>(EntityId, LiveUnit&, const Impl::ApproachPlan&)> plan_approach;
    std::function<core::Result<void>(std::size_t, CollisionWorld&)> world_for;
    std::deque<PlayerCommand>& concentrate_batches;
    std::vector<SpaceBody>& concentrate_new_bodies;
    CommandKey& concentrate_command_key;

    std::vector<LiveUnit*> ordinary_ability_holders(EntityId unit_id, AbilityKind kind) const;
    core::Result<RejectReason> apply_ability(EntityId unit_id, const AbilityPayload& payload, SeatId caller = {}) const;
private:
    core::Result<RejectReason> switch_ordinary_ability(const AbilityPayload& payload,
        const std::vector<LiveUnit*>& holders, auto& slot_of, auto& profile_of, const std::uint64_t& command_tick,
        const std::uint64_t& frame, std::vector<PlayerEconomy>& ledgers, detail::MapStage<CraftState>& crafts,
        UnitStage& staged, std::vector<EntityId>& changed_speed, bool& hunt_stopped, bool& switched_any) const;
    core::Result<RejectReason> apply_blast(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, UnitStage& staged) const;
    core::Result<RejectReason> apply_corrupt_systems(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, std::map<EntityId, ArrivalState>& arrivals, const std::uint64_t& frame,
        UnitStage& staged, const MotionTable& table) const;
    core::Result<RejectReason> apply_replenish_wingmen(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, TacticalSession::PlacementWork& reinforcement_work,
        detail::MapStage<SquadronState>& minds, detail::MapStage<CraftState>& crafts,
        std::map<EntityId, ArrivalState>& arrivals, std::vector<PlayerEconomy>& ledgers,
        std::vector<PlayerCommand>& pad_requests, std::map<EntityId, PopulationShare>& shares,
        std::vector<Squadron>& arrived_squadrons, std::vector<std::pair<EntityId, PlayerId>>& earners,
        EntityId& next_id, UnitStage& staged, const SquadronTable& squadron_table,
        std::map<EntityId, PadState>& pads, std::map<EntityId, ConstructionState>& construction) const;
    core::Result<RejectReason> apply_spawned_ability(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick) const;
    // WFP-02 (#10210): a FOW_REVEAL_PING naming a game-object type creates one owned object of it at the point.
    core::Result<void> create_ping_object(EntityId source_id, TypeId type, const math::Vec3& position,
        const std::uint64_t& command_tick) const;
    core::Result<RejectReason> apply_beam_ability(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, std::vector<PlayerEconomy>& ledgers, UnitStage& staged) const;
    core::Result<RejectReason> apply_concentrate_fire(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, std::map<EntityId, ArrivalState>& arrivals,
        std::vector<PlayerEconomy>& ledgers, UnitStage& staged, const detail::CombatWorld& view) const;
    core::Result<RejectReason> apply_buzz_droids(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, detail::MapStage<SquadronState>& minds, EntityId& next_id,
        const std::uint64_t& frame, UnitStage& staged, const SquadronTable& squadron_table,
        const MotionTable& table, SeatId caller) const;
    core::Result<RejectReason> apply_lucky_shot(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, detail::MapStage<SquadronState>& minds, UnitStage& staged) const;
    core::Result<RejectReason> apply_ion_cannon_shot(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, detail::MapStage<SquadronState>& minds, UnitStage& staged,
        const SquadronTable& squadron_table) const;
    core::Result<RejectReason> apply_ordinary_ability(EntityId unit_id, const AbilityPayload& payload,
        const std::uint64_t& command_tick, detail::MapStage<SquadronState>& minds,
        detail::MapStage<CraftState>& crafts, std::vector<PlayerEconomy>& ledgers, const std::uint64_t& frame,
        UnitStage& staged, const SquadronTable& squadron_table, const MotionTable& table) const;
public:
    core::Result<RejectReason> apply_area_ability(EntityId unit_id, const AreaAbilityPayload& payload) const;
    core::Result<RejectReason> apply_manual_target(EntityId unit_id, const ManualTargetPayload& payload,
        PlayerId issuer, bool player_clock = true) const;
    core::Result<void> special_fire(const PlayerCommand& command, const SpecialFirePayload& payload, PlayerId issuer) const;
    core::Result<void> repair_hardpoint(const PlayerCommand& command, const RepairHardpointPayload& payload, PlayerId issuer) const;
    core::Result<void> economy(const PlayerCommand& command) const;
};

// Phase-local path lanes and command preparation; ordered callers retain all barriers.
struct Tick::PlanLanes final {
    explicit PlanLanes(Tick& owner)
        : phase(owner), paths(owner.impl_->motion.avoidance ? owner.impl_->motion.avoidance->search_budget : 0) {}

    Tick& phase;
    // OR-28: what the slot search of an approach reads beside its nominal slot, and where the unit goes without one.
    struct ApproachRing {
        math::Vec3 centre{};   // the aimed point's predicted position, the centre of the rings
        math::Vec3 target{};   // the aimed point now
        math::Vec3 fallback{}; // the place the unit already had around the target, the target itself on the first mapping
        math::Vec3 previous{}; // that place as an offset from the target
    };
    struct PlanJob {
        EntityId unit{};
        math::Vec3 destination{};
        std::optional<math::Fixed> max_speed;
        std::size_t layer{};
        CommandKey order{};
        std::uint32_t rank{};
        bool landing{};
        std::optional<ApproachRing> approach{}; // OR-28; absent for ordinary moves and landed searches.
    };
    std::vector<PlanJob> pending;
    SpacePathService::Lanes<4> paths;
    std::deque<PlayerCommand> concentrate_batches;
    std::vector<SpaceBody> concentrate_new_bodies;
    CommandKey concentrate_command_key{};
    std::optional<std::deque<PlayerCommand>> waypoint_legs;
    std::deque<PlayerCommand> autofire_commands;
    std::set<EntityId> autofire_switched;

    core::Result<void> submit(const EntityId unit_id, const LiveUnit& live, const std::size_t layer, const std::optional<std::uint64_t> clip);
    core::Result<void> publish(const EntityId unit_id, const LiveUnit& live, const Impl::SlicedSearch& search);
    core::Result<void> world_for(const std::size_t layer, CollisionWorld& collisions, EntityId mover = invalid_entity_id);
    core::Result<void> unit_failure(const EntityId unit_id, const core::Diagnostic& error);
    bool turn_started{};
    core::Result<void> start_fleet(const std::vector<PlanJob>& jobs, CollisionWorld& mapping);
    core::Result<void> start_sliced(const PlanJob& job, const CollisionWorld* snapshot = nullptr);
    core::Result<void> land(const PlanJob& job);
    std::optional<std::pair<EntityId, core::Diagnostic>> park_fleets();
    std::optional<std::pair<EntityId, core::Diagnostic>> plan_pending();
    core::Result<void> spread_squadrons(const std::vector<EntityId>& squadrons, bool lanes = true);
    core::Result<void> plan_group(const PlayerCommand& command, const std::vector<EntityId>& group);
    core::Result<void> plan_approach(const EntityId unit_id, LiveUnit& live, const Impl::ApproachPlan& plan);
    core::Result<void> replan(const EntityId unit_id);
    core::Result<void> queue_targeted_autofire();
    core::Result<void> prepare_paths();
    core::Result<void> prepare_commands();
    core::Result<void> finish();
    core::Result<void> scripted_damage(const PlayerCommand& command, const DamagePayload* damage, const EntityId unit_id,
        const DurabilityProfile* profile, const Hit* projectile = nullptr, DamageKind kind = DamageKind::unspecified);
    core::Result<void> scripted_teleport(const ScriptTeleportPayload& teleport, const EntityId unit_id);
    core::Result<void> scripted_teleport_position(const ScriptTeleportPositionPayload& teleport, const EntityId unit_id);
    core::Result<void> scripted_hyperspace_in(const ScriptHyperspaceInPayload& hyperspace, const EntityId unit_id);
    core::Result<void> scripted_hyperspace_away(const ScriptDespawnPayload& despawn, const EntityId unit_id);
    core::Result<void> scripted_cancel_hyperspace(const EntityId unit_id);
    core::Result<void> attack_detour(const AttackDetourPayload& detour, const EntityId unit_id);
    core::Result<void> place_scripted(const EntityId unit_id, const math::Vec3& position, const math::Quat* rotation, const bool squadron_part = false);
    core::Result<void> scripted_change_owner(const ScriptChangeOwnerPayload& change, const std::vector<EntityId>& units);
    core::Result<void> apply_cinematic(const PlayerCommand& command, const RetreatCinematicPayload* cinematic, const PlayerId issuer);
    core::Result<void> apply_retreat(const PlayerCommand& command, const RetreatPayload* retreat, const PlayerId issuer);
    core::Result<void> apply_beacon(const PlayerCommand& command, const BeaconPayload* beacon, const PlayerId issuer);
    core::Result<void> apply_reveal(const PlayerCommand& command, const RevealAllPayload* reveal, const PlayerId issuer);
    core::Result<void> apply_local_reveal(const PlayerCommand& command, const ScriptFogRevealPayload& reveal, PlayerId issuer);
};

} // namespace eawr::sim::tactical::session_detail
