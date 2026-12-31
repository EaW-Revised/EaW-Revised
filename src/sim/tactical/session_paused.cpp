#include "eawr/sim/tactical/session.hpp"

#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "motion_internal.hpp"
#include "session_impl.hpp"
#include "session_services.hpp"
#include "staging.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace eawr::sim::tactical {

namespace {

// The replay's PAUS extension holds at most this many keys (its body is limited to 65535 bytes).
constexpr std::size_t max_paused_frame_commands = 3000;

} // namespace

// TM-10a: purchases, cancellations and call-ins run while the world is paused. The command runs against the committed world
// between two ticks, with the code a tick runs for it (execute_economy), on copies of every map it touches; the births are
// then published the way stage_spawn publishes a staged unit. No world service runs: nothing moves, shoots, recharges or
// earns, and the completed tick does not change. Returns false, changing nothing, when this birth must wait for the next tick.
core::Result<bool> TacticalSession::Impl::service_paused_economy(const PlayerCommand& command, bool call_ins_only) {
    using Result = core::Result<bool>;
    const auto tick = completed_tick;
    if (!paused_economy_payload(command.payload) || command.debug || land) return Result::success(false);
    if (!std::holds_alternative<ReinforcePayload>(command.payload)) {
        const auto player = economy.player_at(command.key.player_id, tick);
        if (player && player->ai) return Result::success(false);
    }
    // execute_economy reads the tick's ownership scratch for prerequisites and current limits.
    // Between ticks the committed census includes every birth, even an earlier paused call-in.
    if (std::holds_alternative<BuyPayload>(command.payload)) ownership_counts = committed_ownership_counts;
    UnitStage staged(sorted_live());
    auto accounts = ledgers;
    auto arrival_rows = arrivals;
    auto share_rows = shares;
    auto flights = crafts;
    auto orders = minds;
    detail::MapStage<CraftState> staged_flights(flights);
    detail::MapStage<SquadronState> staged_orders(orders);
    std::vector<Squadron> born_groups;
    auto earner_rows = earners;
    auto pad_rows = pads;
    auto construction_rows = construction;
    ObjectStage<PadState> pad_stage_local;
    ObjectStage<ConstructionState> construction_stage_local;
    std::vector<EntityId> born_spawners;
    std::vector<PlayerCommand> pad_requests;
    std::vector<BattleEconomyCue> cues;
    EntityId next = next_id;
    EconomyStage stage{accounts, arrival_rows, share_rows, staged_flights, staged_orders, born_groups, born_spawners,
        earner_rows, next, pad_rows, construction_rows, pad_requests, pad_stage_local, construction_stage_local, cues};
    std::vector<Event> events;
    if (auto executed_command = execute_economy(command, tick, staged, stage, events, nullptr, false); !executed_command)
        return Result::failure(executed_command.error());
    auto live = staged.release();
    std::vector<EntityId> created;
    for (const auto& unit : live) {
        if (!handles.contains(unit.state.entity_id)) created.push_back(unit.state.entity_id);
    }
    // What the paused frame cannot yet do for a created object: the objects whose creation registers state in the tick's
    // serial tail (the planetary weapon registry, the static projectile defences). Such a call-in waits for the next tick, as
    // before; the check is made on the staged births, so the refusal changes nothing.
    for (const auto id : created) {
        const auto found = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
        const auto* unit_combat = combat.find(found->state.type_id);
        if (unit_combat != nullptr && (unit_combat->planetary_weapon || unit_combat->passive_missile_shield_radius.raw() > 0))
            return Result::success(false);
        const auto* unit_ability = abilities.find(found->state.type_id);
        if (unit_ability != nullptr && ability_slot(*unit_ability, AbilityKind::missile_shield)) return Result::success(false);
    }
    std::vector<Event> snapshot_events{current_snapshot->events().begin(), current_snapshot->events().end()};
    snapshot_events.insert(snapshot_events.end(), events.begin(), events.end());
    // Audio consumes a prefix of this tick's cues. Keep that prefix across same-tick publications.
    const auto publish_cues = [&] {
        if (cues.empty()) return;
        const auto previous = current_snapshot->economy_cues();
        if (!call_ins_only) cues.insert(cues.begin(), previous.begin(), previous.end());
        economy_cues = std::make_shared<const std::vector<BattleEconomyCue>>(std::move(cues));
    };
    if (created.empty()) {
        // Purchases and cancels commit the queue, identity counter and credits without creating an object.
        // A refused call-in still discards its staging maps.
        if (!std::holds_alternative<ReinforcePayload>(command.payload)) ledgers = std::move(accounts);
        publish_cues();
        publish_paused_frame(live, {}, std::move(snapshot_events));
        return Result::success(true);
    }
    // The lifecycle gates a birth writes (a named hardpoint's lock, the radar roster, the special weapon gate).
    auto locks = named_ability_locks;
    auto roster = radar_roster;
    auto special_gates = special_disabled_by_hardpoint;
    for (const auto id : created) {
        const auto found = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
        const auto& state = found->state;
        if (const auto* health = durability.find(state.type_id)) {
            if (const auto* handlers = abilities.find(state.type_id)) {
                for (const auto& point : health->hardpoints)
                    if (!point.special_ability_name.empty())
                        static_cast<void>(set_named_ability_lock(locks, state.owner, *handlers, point.special_ability_name, false));
            }
            for (const auto& point : health->hardpoints) {
                if (!point.allows_special_weapon_use) continue;
                for (const auto& player : setup.players)
                    if (allied(state.owner, player.player_id)) special_gates.erase(player.player_id);
            }
        }
        auto slots = radar_slots(state.type_id);
        if (!slots.empty()) {
            record_radar_applied(locks, state.owner, state.type_id);
            roster.insert_or_assign(id, std::move(slots));
        }
    }
    // The births' bonuses, as a tick's bonus phase gives its births (a campaign birth refreshes every unit).
    const EntityId first_new = economy.campaign ? EntityId{0} : next_id;
    std::optional<CommandLedger> new_ledger;
    if (!economy.command_bonuses.empty()) {
        auto changed = update_command_ledger(live, first_new, InlineExecutor{}, &accounts, {}, &locks);
        if (!changed) return Result::failure(changed.error());
        new_ledger.emplace(std::move(changed).value());
        const auto applied = apply_command_bonuses(live, *new_ledger, accounts, first_new, InlineExecutor{});
        if (!applied) return Result::failure(applied.error());
    } else if (!economy.upgrades.empty()) {
        for (const auto id : created) {
            const auto holder = std::lower_bound(live.begin(), live.end(), id,
                [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
            const auto applied = apply_bonuses(*holder, bonuses_for(*holder, true));
            if (!applied) return Result::failure(applied.error());
        }
    }
    if (roster != radar_roster || locks != named_ability_locks) {
        auto radar = publish_named_abilities(live, locks, roster, InlineExecutor{});
        if (!radar) return Result::failure(radar.error());
        snapshot_players = std::move(radar).value();
    }
    // Stage (b): the births' reveal circles, as the tick's fog service marks them (WR-43: an arrival that is not yet enabled holds
    // the circle at its drop point). Only the revealers that have no circle yet mark; the grids are not serviced (no tick runs),
    // so every existing circle, every regrowth phase and every held cell stays as the last tick left it.
    std::optional<FogCells> next_fog;
    std::vector<EntityId> disabled_revealers;
    std::optional<std::array<math::Fixed, max_players>> next_multipliers;
    if (fog) {
        std::vector<UnitState> positions;
        positions.reserve(live.size());
        DisabledReveals disabled;
        for (const auto& unit : live) {
            positions.push_back(unit.state);
            disabled.add(unit);
        }
        disabled.close(arrival_rows);
        disabled_revealers = std::move(disabled.ids);
        const auto& multipliers = new_ledger ? new_ledger->reveal_multipliers : command_ledger.reveal_multipliers;
        auto groups = squadrons.copy();
        for (const auto& group : born_groups) {
            const auto at = std::lower_bound(groups.begin(), groups.end(), group.container,
                [](const Squadron& old, const EntityId id) { return old.container < id; });
            groups.insert(at, group);
        }
        auto sensing = SensorField::build(setup.players, positions, sensors, disabled_revealers, multipliers, groups,
            weather_sight(live));
        if (!sensing) return Result::failure(sensing.error());
        // A changed player reveal range refreshes the stationary revealers of the players it touches (WGT-50), as the tick does.
        std::array<PlayerId, max_players> forced{};
        std::size_t forced_count{};
        if (tracks_player_reveal() && (fog_modifiers_dirty || new_ledger)) {
            const auto current = fog_multipliers(new_ledger ? *new_ledger : command_ledger);
            for (std::size_t i = 0; i < setup.players.size(); ++i)
                if (current[i] != last_fog_multipliers[i]) forced[forced_count++] = setup.players[i].player_id;
            next_multipliers = current;
        }
        next_fog.emplace(*fog);
        const auto advanced = next_fog->advance(tick, false, revealers(sensing.value(), positions, disabled.held), InlineExecutor{}, {},
            std::span<const PlayerId>(forced.data(), forced_count));
        if (!advanced) return Result::failure(advanced.error());
    }
    named_ability_locks = std::move(locks);
    special_disabled_by_hardpoint = std::move(special_gates);
    // Commit. Every structure was staged on a copy, so nothing above changed the session.
    rebuild(live, false);
    if (next_fog) {
        fog = std::move(next_fog);
        if (next_multipliers) { last_fog_multipliers = *next_multipliers; fog_modifiers_dirty = false; }
    }
    ledgers = std::move(accounts);
    arrivals = std::move(arrival_rows);
    shares = std::move(share_rows);
    staged_flights.commit();
    staged_orders.commit();
    crafts = std::move(flights);
    minds = std::move(orders);
    earners = std::move(earner_rows);
    if (!born_groups.empty()) {
        auto groups = squadrons.copy();
        for (auto& group : born_groups) {
            const auto at = std::lower_bound(groups.begin(), groups.end(), group.container,
                [](const Squadron& old, const EntityId id) { return old.container < id; });
            groups.insert(at, std::move(group));
        }
        squadrons = std::move(groups);
    }
    for (const auto id : born_spawners) spawners.emplace(id, initial_spawner(setup.seed, tick + 1, id));
    for (const auto id : created) {
        const auto found = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
        add_starbase(found->state);
    }
    next_id = next;
    if (new_ledger) {
        command_ledger = std::move(*new_ledger);
        if (!fog) fog_modifiers_dirty = tracks_player_reveal();
    }
    publish_cues();
    publish_paused_frame(live, created, std::move(snapshot_events), disabled_revealers);
    return Result::success(true);
}

// Publishes the paused frame: the last tick's snapshot with the births added and the economy, the command result
// and the cues refreshed. Everything the tick derived for the other objects (their visibility, the squadron lines, the death
// spins, the predicted paths) is carried over unchanged; publish_staged would rebuild only what a staged unit needs.
void TacticalSession::Impl::publish_paused_frame(const std::vector<LiveUnit>& live, const std::vector<EntityId>& born,
    std::vector<Event> events, const std::vector<EntityId>& disabled_revealers) {
    const auto previous = current_snapshot;
    std::vector<UnitState> states;
    states.reserve(live.size());
    for (const auto& unit : live) states.push_back(unit.state);
    const auto field = SensorField::build(setup.players, states, sensors, disabled_revealers, command_ledger.reveal_multipliers, squadrons,
        weather_sight(live)).value();
    std::vector<TacticalInstance> instances{previous->instances().begin(), previous->instances().end()};
    for (const auto id : born) {
        const auto found = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
        const auto& unit = *found;
        const auto rotation = banked_rotation(unit.state.rotation, unit.roll).value();
        auto instance = instance_for(unit, math::to_matrix(rotation, unit.state.position).value(), completed_tick);
        instance.visible_to = visible_to(field, fog ? &*fog : nullptr, unit.state.owner, unit.state.position,
            unit.state.type_id, unit.state.rotation);
        instance.reveal_range = field.reveal_range(unit.state.type_id, unit.state.owner, unit.state.entity_id);
        if (const auto arrival = arrivals.find(unit.state.entity_id); arrival != arrivals.end()) {
            instance.arrival = arrival->second.frame;
            instance.arrival_exit = arrival->second.exit;
            instance.arrival_scripted = arrival->second.scripted;
            instance.arrival_opening = arrival->second.opening;
            // PU-37: a hidden arriving unit is seen only by its own team.
            if (instance.arrival_hidden()) {
                std::uint64_t mask = 0;
                for (std::size_t index = 0; index < setup.players.size(); ++index) {
                    if (setup.players[index].team_id == teams.at(unit.state.owner)) mask |= std::uint64_t{1} << index;
                }
                instance.visible_to = mask;
            }
        }
        if (const auto craft = crafts.find(unit.state.entity_id); craft != crafts.end()) {
            instance.craft_velocity_per_frame = craft->second.velocity;
        }
        if (const auto squadron = minds.find(unit.state.entity_id); squadron != minds.end()) {
            instance.squadron_in_idle_grid = squadron->second.idle_cell.has_value();
            if (squadron->second.idle_cell) instance.squadron_idle_anchor = squadron->second.anchor;
            const auto& flight = squadron->second;
            instance.has_movement_path = flight.mode == SquadronMode::move || flight.approach
                || (flight.mode == SquadronMode::escort && !flight.idle_cell);
        }
        const auto at = std::lower_bound(instances.begin(), instances.end(), id,
            [](const TacticalInstance& row, const EntityId value) { return row.entity_id < value; });
        instances.insert(at, std::move(instance));
    }
    // Stage (b): the births' reveal may have uncovered other objects, or hidden none: every object's visibility is read again from
    // the same field and fog rows the tick's visibility phase reads (the objects stay where the last tick left them).
    if (!born.empty() && fog && instances.size() == live.size()) {
        for (std::size_t index = 0; index < live.size(); ++index) {
            const auto& state = live[index].state;
            auto& instance = instances[index];
            instance.visible_to = visible_to(field, &*fog, state.owner, state.position, state.type_id, state.rotation);
            instance.reveal_range = std::binary_search(disabled_revealers.begin(), disabled_revealers.end(), state.entity_id)
                ? std::nullopt : field.reveal_range(state.type_id, state.owner, state.entity_id);
            if (instance.arrival_hidden()) {
                std::uint64_t mask = 0;
                for (std::size_t player = 0; player < setup.players.size(); ++player)
                    if (setup.players[player].team_id == teams.at(state.owner)) mask |= std::uint64_t{1} << player;
                instance.visible_to = mask;
            }
        }
    }
    for (const auto& unit : live)
        if (unit.waypoints && !unit.waypoints->points.empty()) waypoint_queues_present = true;
    auto tsw_rows = tsw_views(instances);
    current_snapshot = std::make_shared<const TacticalSnapshot>(completed_tick, snapshot_players, std::move(instances),
        std::move(events), std::vector<CombatEvent>{previous->combat_events().begin(), previous->combat_events().end()},
        projectiles, outcome,
        std::vector<SpinningCraft>{previous->spinning().begin(), previous->spinning().end()},
        std::vector<SquadronTarget>{previous->squadron_targets().begin(), previous->squadron_targets().end()}, squadrons,
        economy_views(ledgers, shares), pad_views(), quits, losses, productions, manual_clock_views(), economy_cues,
        ability_spawns, retreat_views(), garrison_timer_views(), beacons, setup.controllers, std::move(tsw_rows),
        std::vector<SnapshotPredictedPath>{previous->predicted_paths().begin(), previous->predicted_paths().end()},
        scan_debug_use(), land_passenger_views(), land_beam_views(), land_cues, land_ability_runs(), initial_movement, movement_rules,
        land_base_shield_views(live),
        std::vector<JammingEffect>{previous->jammers().begin(), previous->jammers().end()},
        TacticalSnapshot::publish_stances(combat, previous.get()), land_strike_views(live));
}

core::Result<bool> TacticalSession::execute_in_paused_frame(const PlayerCommand& command) {
    return admit_paused(command, bool(impl_->setup.campaign));
}

core::Result<bool> TacticalSession::reinforce_in_paused_frame(const PlayerCommand& command) {
    return admit_paused(command, true);
}

core::Result<bool> TacticalSession::admit_paused(const PlayerCommand& command, bool call_ins_only) {
    using Result = core::Result<bool>;
    if (impl_->land || impl_->object_turn_running || command.debug
        || (call_ins_only ? !std::holds_alternative<ReinforcePayload>(command.payload)
                          : impl_->setup.controllers || command.origin != CommandOrigin::ordinary || !paused_economy_payload(command.payload))
        || command.key.tick != impl_->completed_tick || impl_->outcome
        || (!call_ins_only && !impl_->paused_frame_due.empty() && impl_->paused_frame_due.begin()->tick == command.key.tick)
        || impl_->reinforcement_searches.contains(command.key)
        || impl_->paused_frame_ran.size() + impl_->paused_frame_due.size() >= max_paused_frame_commands
        || !impl_->order_room(command))
        return Result::success(false);
    // The ordinary admission, except the issuer's sequence order: a command that skips an earlier queued order of the same
    // player only runs first, and the order after it still follows that player's last accepted command.
    if (auto admitted = admit(command); !admitted) return Result::failure(admitted.error());
    if (impl_->pending.contains(command.key) || impl_->paused_frame_ran.contains(command.key))
        return Result::failure(detail::diagnostic(diagnostic_codes::order,
            command_context(command.key) + ": this command key is already in the session"));
    // PAUS has no arrival-order field. Births share an entity allocator and can change
    // another player's placement, so even across issuers only append in replay order.
    if (!call_ins_only && !impl_->paused_frame_ran.empty() && command.key < *impl_->paused_frame_ran.rbegin())
        return Result::success(false);
    auto serviced = impl_->service_paused_economy(command, call_ins_only);
    if (!serviced) return serviced;
    if (!serviced.value()) return Result::success(false);
    impl_->record_paused_frame(command);
    return Result::success(true);
}

void TacticalSession::Impl::record_paused_frame(const PlayerCommand& command) {
    executed.push_back(command);
    paused_frame_ran.insert(command.key);
    paused_frame_tick_open = true;
    // The command counts as its issuer's submission, so the cursor a save keeps is the one the sealed log gives (the greatest key).
    const std::pair key{command.key.tick, command.key.sequence};
    const auto [cursor, inserted] = last_submitted.try_emplace(command.key.player_id, key);
    if (!inserted && cursor->second < key) cursor->second = key;
}

void TacticalSession::mark_paused_frame(const CommandKey& key) { impl_->paused_frame_due.insert(key); }

core::Result<void> TacticalSession::run_paused_frame() {
    using Void = core::Result<void>;
    auto& due = impl_->paused_frame_due;
    while (!due.empty() && due.begin()->tick <= impl_->completed_tick) {
        const auto key = *due.begin();
        if (key.tick < impl_->completed_tick)
            return Void::failure(detail::diagnostic(diagnostic_codes::late_command,
                command_context(key) + ": its paused frame has already passed"));
        const auto found = impl_->pending.find(key);
        if (found == impl_->pending.end())
            return Void::failure(detail::diagnostic(diagnostic_codes::malformed,
                command_context(key) + (impl_->setup.campaign ? ": the paused-frame call-in is not a queued command" : ": the paused-frame command is not a queued command")));
        const auto command = found->second;
        auto serviced = impl_->service_paused_economy(command, bool(impl_->setup.campaign));
        if (!serviced) return Void::failure(serviced.error());
        if (!serviced.value())
            return Void::failure(detail::diagnostic(diagnostic_codes::malformed,
                command_context(key) + (impl_->setup.campaign ? ": the paused-frame call-in cannot run in a paused frame" : ": the paused-frame command cannot run in a paused frame")));
        impl_->pending.erase(found);
        due.erase(due.begin());
        impl_->record_paused_frame(command);
    }
    return Void::success();
}

} // namespace eawr::sim::tactical
