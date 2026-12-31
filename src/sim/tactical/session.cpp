#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "blast_internal.hpp"
#include "fighters_internal.hpp"
#include "motion_internal.hpp"
#include "orders_internal.hpp"
#include "staging.hpp"
#include "session_impl.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"

#include "../../../third_party/entt/single_include/entt/entt.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace eawr::sim::tactical {

namespace {
// A dedicated, stateless SplitMix64 rank: this must not advance the battle RNG.
[[nodiscard]] constexpr std::uint64_t controller_rank(std::uint64_t seed, EntityId id) noexcept {
    auto value = (seed ^ id ^ 0x636f6e74726f6c73ULL) + 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}
}

core::Result<void> split_initial_controllers(TacticalSetup& setup, const EconomyRules& economy) {
    if (!setup.controllers) return core::Result<void>::success();
    auto prepared = setup;
    auto& units = prepared.units;
    std::sort(units.begin(), units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    std::map<EntityId, UnitState*> by_id;
    for (auto& unit : units) {
        if (!by_id.emplace(unit.entity_id, &unit).second)
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "duplicate initial controller unit"));
    }
    std::set<EntityId> members;
    for (const auto& squadron : prepared.squadrons)
        members.insert(squadron.members.begin(), squadron.members.end());
    const auto population = [&](const UnitState& unit) {
        const auto type = purchase_identity(unit);
        if (economy.campaign) {
            const auto found = std::lower_bound(economy.campaign_population.begin(), economy.campaign_population.end(), type,
                [](const auto& row, const auto id) { return row.first < id; });
            return found != economy.campaign_population.end() && found->first == type ? found->second : 0U;
        }
        for (const auto& menu : economy.menus) if (const auto* option = menu.find(type)) return option->population;
        return 0U;
    };
    for (const auto& faction : prepared.controllers->factions) {
        std::vector<SeatId> seats;
        for (const auto& seat : prepared.controllers->seats)
            if (seat.active && seat.player == faction.player
                && seat.kind == (faction.mode == FactionController::humans ? SeatKind::human : SeatKind::ai))
                seats.push_back(seat.seat);
        std::sort(seats.begin(), seats.end());
        struct Root { UnitState* unit; std::uint32_t population; std::uint64_t rank; };
        std::vector<Root> roots;
        for (auto& unit : units) {
            if (unit.owner != faction.player) continue;
            unit.controller_seat = {};
            if (unit.control == UnitControl::shared_structure) continue;
            unit.control = UnitControl::mobile;
            if (!members.contains(unit.entity_id)) roots.push_back({&unit, population(unit), controller_rank(prepared.seed, unit.entity_id)});
        }
        if (seats.empty() && !roots.empty()) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "initial mobile controller faction has no eligible seat"));
        std::sort(roots.begin(), roots.end(), [](const auto& a, const auto& b) {
            if (a.population != b.population) return a.population > b.population;
            if (a.rank != b.rank) return a.rank < b.rank;
            return a.unit->entity_id < b.unit->entity_id;
        });
        for (std::size_t i = 0; i < roots.size(); ++i) roots[i].unit->controller_seat = seats[i % seats.size()];
    }
    for (const auto& squadron : prepared.squadrons) {
        const auto root = by_id.find(squadron.container);
        if (root == by_id.end()) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "initial controller squadron root is absent"));
        for (const auto id : squadron.members) {
            const auto member = by_id.find(id);
            if (member == by_id.end() || member->second->owner != root->second->owner)
                return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                    "initial controller squadron member differs from root"));
            member->second->control = root->second->control;
            member->second->controller_seat = root->second->controller_seat;
        }
    }
    if (auto valid = validate_controllers(prepared); !valid) return valid;
    setup = std::move(prepared);
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::set_initial_controller_policy(BattleControllerPolicy policy) {
    if (!impl_->setup.controllers || impl_->completed_tick != 0 || !impl_->pending.empty()
        || !impl_->executed.empty() || impl_->object_turn_running || impl_->land)
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "controller role installation requires an idle opt-in child at tick zero"));
    auto setup = impl_->setup;
    setup.controllers = std::move(policy);
    if (auto split = split_initial_controllers(setup, impl_->economy); !split) return split;
    auto binding = impl_->campaign_binding;
    if (setup.campaign) {
        TacticalReplay recording; recording.setup = setup;
        const auto encoded = write_replay(recording);
        if (!encoded) return core::Result<void>::failure(encoded.error());
        binding = core::sha256(encoded.value());
    }
    auto live = impl_->sorted_live();
    for (auto& unit : live) {
        const auto found = std::lower_bound(setup.units.begin(), setup.units.end(), unit.state.entity_id,
            [](const auto& row, const auto id) { return row.entity_id < id; });
        if (found == setup.units.end() || found->entity_id != unit.state.entity_id)
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "initial controller unit differs from setup"));
        unit.state.control = found->control;
        unit.state.controller_seat = found->controller_seat;
    }
    impl_->setup = std::move(setup);
    impl_->controller_entry = impl_->setup;
    impl_->campaign_binding = binding;
    impl_->rebuild(live, false);
    impl_->publish_staged(live, {}, {});
    return core::Result<void>::success();
}

const std::optional<BattleControllerPolicy>& TacticalSession::controller_policy() const noexcept {
    return impl_->setup.controllers;
}
const TacticalSetup& TacticalSession::initial_setup() const noexcept {
    return impl_->controller_entry ? *impl_->controller_entry : impl_->setup;
}

std::span<const DepartureControl> TacticalSession::departure_controls() const noexcept { return impl_->departure_controls; }

std::span<const PlayerId> TacticalSession::basic_ai_players() const noexcept { return impl_->basic_ai; }

core::Result<AdmittedSeatCommand> TacticalSession::submit_human(const SeatBinding& binding,
    const SeatCommand& command, const std::uint64_t faction_sequence) {
    if (impl_->setup.departure_policy && std::any_of(impl_->quits.begin(), impl_->quits.end(),
        [&](const PlayerQuit& quit) { return quit.player == binding.player; }))
        return core::Result<AdmittedSeatCommand>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "departed human controller cannot submit"));
    auto admitted = admit_human_command(binding, command);
    if (!admitted) return admitted;
    // Without a controller policy this path would otherwise drop the seat before submit().
    if (impl_->land && std::holds_alternative<QuitPayload>(command.payload))
        return core::Result<AdmittedSeatCommand>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "a seat cannot quit a standalone land skirmish"));
    admitted.value().command.key.sequence = faction_sequence;
    if (impl_->setup.controllers) {
        admitted.value().command.issuing_seat = binding.seat;
        admitted.value().command.origin = CommandOrigin::seat;
    }
    const auto submitted = submit(admitted.value().command);
    if (!submitted) return core::Result<AdmittedSeatCommand>::failure(submitted.error());
    return admitted;
}

namespace {
// The seat where the order names one (two seats may share a player), else the player.
std::uint64_t order_issuer(const PlayerCommand& command) noexcept {
    return command.issuing_seat.value != 0 ? (std::uint64_t{1} << 32) | command.issuing_seat.value
                                           : std::uint64_t{command.key.player_id};
}
} // namespace

// #12483: half of the limit is reserved in equal parts, one per player and controller seat; the other half is for whoever comes
// first. An issuer inside its own part is always taken, whatever the others sent. The verdict on a set of orders depends only on
// the count per issuer, never on their arrival order, so a restore that submits the recorded orders again takes all of them.
bool TacticalSession::Impl::order_room(const PlayerCommand& command) {
    const std::uint64_t total = executed.size() + pending.size();
    if (total >= order_bound) return false;
    if (total < order_bound / 2) return true;
    auto& tally = order_tally;
    if (!tally.counted || tally.tick != completed_tick || tally.executed != executed.size() || tally.pending != pending.size()) {
        if (tally.settled > executed.size()) tally = {};
        for (; tally.settled < executed.size() && executed[tally.settled].key.tick < completed_tick; ++tally.settled)
            ++tally.past[order_issuer(executed[tally.settled])];
        tally.now = tally.past;
        for (auto index = tally.settled; index < executed.size(); ++index) ++tally.now[order_issuer(executed[index])];
        for (const auto& [key, queued] : pending) ++tally.now[order_issuer(queued)];
        tally.counted = true;
        tally.tick = completed_tick;
        tally.executed = executed.size();
        tally.pending = pending.size();
    }
    const std::size_t issuers = std::max<std::size_t>(1, setup.players.size() + (setup.controllers ? setup.controllers->seats.size() : 0));
    const std::uint64_t reserve = order_bound / (2 * issuers);
    const auto own = tally.now.find(order_issuer(command));
    if ((own == tally.now.end() ? 0 : own->second) < reserve) return true;
    std::uint64_t kept = (issuers - std::min(issuers, tally.now.size())) * reserve;
    for (const auto& [issuer, count] : tally.now) kept += count < reserve ? reserve - count : 0;
    return total + kept < order_bound;
}

void TacticalSession::Impl::queue_order(const PlayerCommand& command) {
    pending.emplace(command.key, command);
    auto& tally = order_tally;
    if (tally.counted && tally.tick == completed_tick && tally.executed == executed.size() && tally.pending + 1 == pending.size()) {
        ++tally.now[order_issuer(command)];
        ++tally.pending;
    }
}

void TacticalSession::set_order_bound(const std::uint64_t bound) noexcept { impl_->order_bound = std::min(bound, max_commands); }

core::Result<void> TacticalSession::submit(const PlayerCommand& command) {
    if (auto admitted = admit(command); !admitted) return admitted;
    const auto context = command_context(command.key);
    const std::pair key{command.key.tick, command.key.sequence};
    const auto previous = impl_->last_submitted.find(command.key.player_id);
    if (previous != impl_->last_submitted.end() && !(previous->second < key)) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::order,
            context + ": does not follow the issuer's previous command (tick "
                + std::to_string(previous->second.first) + ", sequence "
                + std::to_string(previous->second.second) + ")"));
    }
    if (!impl_->order_room(command)) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
            context + ": session command count limit reached"));
    }
    impl_->queue_order(command);
    impl_->last_submitted.insert_or_assign(command.key.player_id, key);
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::admit(const PlayerCommand& command) const {
    // G-02/G-07: garrison and unload orders belong to the land garrison service (session_land_garrison.cpp).
    if (!impl_->land && (std::holds_alternative<LandGarrisonPayload>(command.payload)
        || std::holds_alternative<LandUnloadPayload>(command.payload)))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "land garrison commands need a land session"));
    if (!impl_->land && std::holds_alternative<LandStrikePayload>(command.payload))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "land strike commands need a land session"));
    if (!impl_->land && std::holds_alternative<ScriptForceWeatherPayload>(command.payload))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "a weather change needs a land session"));
    // WAS-25: the plan pays when it reserves, before the prepaid buy. Only the AI engine sends this order.
    if (impl_->land && std::holds_alternative<AiReservationDebitPayload>(command.payload)) {
        const auto* account = impl_->economy.player(command.key.player_id);
        if (command.debug || command.origin == CommandOrigin::seat || !account || !account->ai)
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                "a land reservation debit requires an AI account and a non-debug engine command"));
    }
    if (impl_->land && session_detail::land_object_route(command.payload)
        && (command.origin == CommandOrigin::seat || (command.debug && !std::holds_alternative<DamagePayload>(command.payload)
                && !battle_heal(command.payload))))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "land object script orders cannot come from a seat, and the debug console gives only kill and heal"));
    const bool local_land_quit = impl_->land && std::holds_alternative<QuitPayload>(command.payload)
        && !command.debug && command.origin == CommandOrigin::ordinary && command.issuing_seat.value == 0
        && session_detail::land_quit_enemy(impl_->setup, impl_->victory, impl_->economy, command.key.player_id);
    // LC-57, LC-42..51: land economy includes engine grants. Object commands use the impact journal.
    // The rejection below describes the player routes. Engine commands still require valid provenance.
    if (impl_->land && (!std::holds_alternative<MovePayload>(command.payload)
        && !std::holds_alternative<StopPayload>(command.payload)
        && !std::holds_alternative<AttackPayload>(command.payload)
        && !session_detail::land_economy_route(command.payload)
        && !session_detail::land_object_route(command.payload)
        && !local_land_quit
        && !battle_switch(command.payload)
        && !std::holds_alternative<RevealAllPayload>(command.payload)
        && !std::holds_alternative<ScriptFogRevealPayload>(command.payload)
        && !std::holds_alternative<ScriptForceWeatherPayload>(command.payload)
        && !std::holds_alternative<BeaconPayload>(command.payload)
        && !std::holds_alternative<LandGarrisonPayload>(command.payload)
        && !std::holds_alternative<LandUnloadPayload>(command.payload)
        && !std::holds_alternative<LandStrikePayload>(command.payload)
        && !std::holds_alternative<AbilityPayload>(command.payload)
        && !std::holds_alternative<AreaAbilityPayload>(command.payload)))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "land sessions accept move, stop, attack, garrison, unload, strike, reveal-all, script fog reveal, beacon, local human quit, ability, buy, cancel, pad, reinforce and debug money, complete, damage, ceasefire, recharge, instantbuild, endbattle, kill, heal and spawn only; attack-move and guard are not supported"));
    if (impl_->land) if (const auto* move = std::get_if<MovePayload>(&command.payload); move && (move->append || move->through_hazards || move->final_yaw))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "land move does not support waypoints, hazard overrides or a final facing"));
    if (impl_->object_turn_running) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "submit during an object-turn provider call"));
    }
    if (auto provenance = validate_command_provenance(command, initial_setup()); !provenance) return provenance;
    if (impl_->setup.controllers && command.origin == CommandOrigin::seat) {
        const auto& seats = impl_->setup.controllers->seats;
        const auto seat = std::lower_bound(seats.begin(), seats.end(), command.issuing_seat,
            [](const auto& row, const auto id) { return row.seat < id; });
        // A campaign token is qualified by its owner/pool at the ordered call.
        // Other embedded engine routes must not reach execution with a human seat.
        if (seat != seats.end() && seat->kind == SeatKind::human
            && !std::holds_alternative<ReinforcePayload>(command.payload) && !command.debug && !human_wire_payload(command.payload))
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                "human controller cannot issue an engine-only tactical route"));
    }
    const auto context = command_context(command.key);
    const auto shape = detail::validate_command_shape(command, impl_->setup.players, context, {},
        impl_->setup.domain == BattleDomain::land, impl_->setup.controllers.has_value());
    if (!shape) {
        return shape;
    }
    if (const auto* cancel = std::get_if<CancelPayload>(&command.payload);
        cancel != nullptr && cancel->entry_id != 0 && !impl_->setup.queue_identities) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            context + ": cancel entry requires QIDS extension"));
    }
    if (command.key.tick >= max_ticks) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
            context + ": tick exceeds the tactical tick limit"));
    }
    if (command.key.tick < impl_->completed_tick) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::late_command,
            context + ": tick " + std::to_string(command.key.tick)
                + " has already executed; the next tick to execute is "
                + std::to_string(impl_->completed_tick)));
    }
    return core::Result<void>::success();
}

void TacticalSession::set_damage_notifications(const bool enabled) noexcept { impl_->publish_damage_changes = enabled; }

void TacticalSession::set_state_hasher(std::shared_ptr<StateHasher> hasher) noexcept { impl_->hasher = std::move(hasher); }

void TacticalSession::set_state_hash_policy(const StateHashPolicy policy) noexcept { impl_->hash_policy = policy; }

StateHashPolicy TacticalSession::state_hash_policy() const noexcept { return impl_->hash_policy; }
void TacticalSession::set_state_bytes_kept(const bool kept) noexcept { impl_->state_bytes_kept = kept; }

core::Result<void> TacticalSession::submit_reinforcement_search(const PlayerCommand& command,
    const ReinforcementSearch search) {
    if (!std::holds_alternative<ReinforcePayload>(command.payload)
        || (search.attempt != 0 && (search.attempt - 1) % 10 != 0)) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::command_rejected,
            "SAE-10 search expects an ordinary reinforcement and a complete ring"));
    }
    if (auto submitted = submit(command); !submitted) return submitted;
    impl_->reinforcement_searches.emplace(command.key, search);
    return core::Result<void>::success();
}

std::optional<TacticalSession::ReinforcementSearchResult> TacticalSession::reinforcement_search_result(
    const PlayerId player, const std::uint64_t token) const {
    const auto found = impl_->reinforcement_search_results.find({player, token});
    return found != impl_->reinforcement_search_results.end() ? std::optional(found->second) : std::nullopt;
}

void TacticalSession::set_commit_observer(std::function<void(std::string_view, bool)> observer) {
    impl_->commit_observer = std::move(observer);
}
TacticalSession::TickWork TacticalSession::tick_work() const noexcept { return impl_->tick_work; }

std::uint64_t TacticalSession::completed_tick() const noexcept { return impl_->completed_tick; }
std::optional<TswState> TacticalSession::tsw_state(const EntityId id) const {
    const auto found = impl_->tsw_states.find(id);
    return found == impl_->tsw_states.end() ? std::nullopt : std::optional<TswState>(found->second);
}
TswWorld TacticalSession::tsw_world() const { return impl_->tsw_world; }
const StoryWorld& TacticalSession::story_world() const noexcept { return impl_->story_world; }
bool TacticalSession::tsw_planet_destroyed() const noexcept { return impl_->tsw_world.planet_destroyed; }
bool TacticalSession::tsw_gate_open() const noexcept {
    return impl_->setup.tsw && ::eawr::sim::tactical::tsw_gate_open(impl_->setup.tsw->conflict) && !impl_->tsw_world.planet_destroyed;
}
BattleDomain TacticalSession::domain() const noexcept { return impl_->setup.domain; }
bool TacticalSession::debug_permitted() const noexcept { return impl_->setup.debug_permitted; }
DebugUse TacticalSession::debug_use() const noexcept { return impl_->scan_debug_use(); }
std::vector<DebugUseRecord> TacticalSession::debug_use_records(const std::uint64_t from_ordinal, const std::size_t limit) const {
    std::vector<DebugUseRecord> records;
    std::uint64_t ordinal = 0;
    for (const auto& command : impl_->executed) {
        if (!command.debug) continue;
        if (ordinal++ < from_ordinal) continue;
        if (records.size() >= limit) break;
        std::string_view verb = "cheat";
        if (std::holds_alternative<CreditGrantPayload>(command.payload)) verb = "money";
        else if (std::holds_alternative<RevealAllPayload>(command.payload)) verb = "reveal";
        else if (std::holds_alternative<ScriptCreateObjectPayload>(command.payload)) verb = "spawn";
        else if (std::holds_alternative<ScriptDespawnPayload>(command.payload) || std::holds_alternative<DamagePayload>(command.payload)) verb = "kill";
        else if (const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload)) {
            switch (cheat->kind) {
            case BattleCheatKind::objects_damaged: verb = "damage"; break;
            case BattleCheatKind::cease_fire: verb = "ceasefire"; break;
            case BattleCheatKind::victory: verb = "victory"; break;
            case BattleCheatKind::end_battle: verb = "endbattle"; break;
            case BattleCheatKind::movement: verb = "movement"; break;
            case BattleCheatKind::remove_type: verb = "remove"; break;
            case BattleCheatKind::complete: verb = "complete"; break;
            case BattleCheatKind::grant_credits: verb = "money"; break;
            case BattleCheatKind::instant_recharge: verb = "recharge"; break;
            case BattleCheatKind::instant_build: verb = "instantbuild"; break;
            case BattleCheatKind::heal: verb = "heal"; break;
            }
        }
        records.push_back({ordinal - 1, command.key.tick, command.key.player_id, command.key.sequence, verb, impl_->debug_applied.contains(command.key)});
    }
    return records;
}
EntityId TacticalSession::next_entity_id() const noexcept { return impl_->next_id; }
std::uint64_t TacticalSession::rng_state() const noexcept { return impl_->rng_state; }
std::span<const Player> TacticalSession::players() const noexcept { return impl_->setup.players; }
std::span<const SensorProfile> TacticalSession::sensors() const noexcept { return impl_->sensors; }
const DurabilityTable& TacticalSession::durability() const noexcept { return impl_->durability; }
const AbilityTable& TacticalSession::abilities() const noexcept { return impl_->abilities; }
const MotionTable& TacticalSession::motion() const noexcept { return impl_->motion; }
const CombatTable& TacticalSession::combat() const noexcept { return impl_->combat; }
const VictoryRules& TacticalSession::victory() const noexcept { return impl_->victory; }
const EconomyRules& TacticalSession::economy() const noexcept { return impl_->economy; }
const MapBox& TacticalSession::map_box() const noexcept { return impl_->map_box; }
std::span<const PlayerEconomy> TacticalSession::ledgers() const noexcept { return impl_->ledgers; }
ProductionCounts TacticalSession::production_counts(const PlayerId player, const TypeId type) const {
    if (impl_->player_of(player) == nullptr) return {};
    return impl_->production_counts(player, type, impl_->ledgers, true);
}
const BuildOption* TacticalSession::build_option(const PlayerId player, const EntityId producer, const TypeId type) const {
    if (impl_->player_of(player) == nullptr || impl_->economy.disabled_types.contains(type)) return nullptr;
    const auto found = impl_->handles.find(producer);
    if (found == impl_->handles.end()) return nullptr;
    const auto& identity = impl_->registry.get<Identity>(found->second);
    LiveUnit unit;
    unit.state.entity_id = producer;
    unit.state.type_id = identity.type_id;
    unit.state.owner = identity.owner;
    if (impl_->land && impl_->setup.debug_permitted) {
        const auto* view = std::as_const(impl_->registry).try_get<ScriptView>(found->second);
        if (view) unit.script_view = view->value;
    }
    const auto pad = impl_->pads.find(producer);
    if (impl_->setup.domain == BattleDomain::land && !impl_->setup.campaign) {
        const auto* point = impl_->economy.pads.point(identity.type_id);
        if (point && !point->build_pad) {
            const auto* health = impl_->registry.try_get<Health>(found->second);
            if (pad == impl_->pads.end() || (health && health->value.hull.raw() <= 0)) return nullptr;
            return impl_->build_option(unit, player, type);
        }
    }
    if (pad != impl_->pads.end()) {
        const auto* builder = impl_->player_of(player);
        const auto* menu = builder != nullptr ? impl_->economy.menu(identity.type_id, builder->faction_id) : nullptr;
        const auto* option = menu != nullptr ? menu->find(type) : nullptr;
        return option != nullptr && option->available && impl_->economy.pads.child(type) != nullptr
            && impl_->allied(player, identity.owner) ? option : nullptr;
    }
    return impl_->build_option(unit, player, type);
}
const std::map<EntityId, PadState>& TacticalSession::pads() const noexcept { return impl_->pads; }
const std::map<EntityId, ConstructionState>& TacticalSession::construction() const noexcept { return impl_->construction; }
const LandSessionContent::BuilderSeller* TacticalSession::land_builder_seller(const EntityId member) const {
    if (!impl_->land) return nullptr;
    const auto source = unit_state(member);
    return source && impl_->land->build_site(*source) ? impl_->land->seller(source->type_id) : nullptr;
}
bool TacticalSession::pad_sale_allowed(const PlayerId player, const EntityId child, const bool single_step) const {
    const auto found = impl_->handles.find(child);
    if (found == impl_->handles.end() || impl_->economy.player(player) == nullptr) return false;
    if (impl_->land && impl_->setup.debug_permitted) {
        const auto* view = std::as_const(impl_->registry).try_get<ScriptView>(found->second);
        if (view && is_land_console_spawn(view->value.identity)) return false;
    }
    const auto& identity = impl_->registry.get<Identity>(found->second);
    const auto parent = std::find_if(impl_->pads.begin(), impl_->pads.end(),
        [child](const auto& entry) { return entry.second.constructed == child; });
    if (impl_->land && parent != impl_->pads.end()) {
        const auto* seller = land_builder_seller(parent->first);
        if (seller) {
            const auto* buyer = impl_->player_of(player);
            const auto* offer = buyer ? session_detail::LandSession::result_offer(*seller, buyer->faction_id, identity.type_id) : nullptr;
            const auto account = impl_->economy.player_at(player, impl_->completed_tick);
            return buyer && buyer->commandable() && account && !account->ai && pad_sale_permission(player, identity.owner,
                offer && offer->sale, &parent->second, single_step);
        }
    }
    if (impl_->land && !impl_->land->content.builder_sellers.empty() && parent == impl_->pads.end()
        && std::binary_search(impl_->land->dynamic_children.begin(),
            impl_->land->dynamic_children.end(), child)) return false;
    return pad_sale_permission(player, identity.owner, impl_->economy.pad_sale(identity.type_id) != nullptr,
        parent != impl_->pads.end() ? &parent->second : nullptr, single_step);
}
core::Result<bool> TacticalSession::pad_build_allowed(const PlayerId player, const EntityId pad) const {
    const auto live = impl_->sorted_live();
    const auto found = std::lower_bound(live.begin(), live.end(), pad,
        [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
    const auto state = impl_->pads.find(pad);
    const auto* builder = impl_->player_of(player);
    if (impl_->land && found != live.end() && found->state.entity_id == pad) {
        if (const auto* seller = impl_->land->seller(found->state.type_id))
            return impl_->land_builder_open(player, found->state, *seller, live, InlineExecutor{});
    }
    if (found == live.end() || found->state.entity_id != pad || state == impl_->pads.end() || builder == nullptr) {
        return core::Result<bool>::success(false);
    }
    const auto* profile = impl_->economy.pads.point(found->state.type_id);
    const auto* menu = impl_->economy.menu(found->state.type_id, builder->faction_id);
    if (profile == nullptr || !profile->build_pad || menu == nullptr || menu->options.empty()
        || !impl_->allied(player, found->state.owner) || impl_->completed_tick < state->second.cooldown_until
        || (impl_->fog && !impl_->fog->revealed(static_cast<std::size_t>(builder - impl_->setup.players.data()), found->state.position))) {
        return core::Result<bool>::success(false);
    }
    std::vector<CaptureCandidate> candidates;
    for (const auto& unit : live) candidates.push_back({{unit.state.entity_id, unit.state.owner, unit.state.position},
        unit.state.type_id, !impl_->arrivals.contains(unit.state.entity_id)});
    return core::Result<bool>::success(pad_construction_allowed(*profile, state->second, player,
        impl_->setup.players, candidates, impl_->economy.pads, pad, found->state.position));
}
const std::map<EntityId, ArrivalState>& TacticalSession::arrivals() const noexcept { return impl_->arrivals; }
core::Result<bool> TacticalSession::reinforcement_point(const PlayerId player, const TypeId type, const math::Vec3& point,
    PlacementWork* work, const std::optional<math::Fixed> facing_yaw) const {
    if (impl_->outcome || impl_->economy.disabled_types.contains(type)) {
        return core::Result<bool>::success(false);
    }
    // #7190: a land battle answers with the land rules (reinforcement points, whole-company fit, cap), not the space ones.
    if (impl_->land) return impl_->land_reinforcement_point(player, type, point);
    UnitStage staged(impl_->sorted_live());
    return impl_->placement_valid(player, type, point, staged, impl_->completed_tick, nullptr, work, nullptr, facing_yaw);
}
const std::optional<BattleOutcome>& TacticalSession::outcome() const noexcept { return impl_->outcome; }
std::vector<UnitState> TacticalSession::units() const { return impl_->sorted_units(); }
std::vector<UnitIdentity> TacticalSession::unit_identities() const { return impl_->sorted_identities(); }
std::optional<UnitState> TacticalSession::unit_state(const EntityId unit) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) return std::nullopt;
    const auto& registry = std::as_const(impl_->registry);
    const auto& identity = registry.get<Identity>(found->second);
    const auto& placement = registry.get<Placement>(found->second);
    const auto* carried = registry.try_get<CarriedHeroes>(found->second);
    return UnitState{unit, identity.type_id, identity.owner, placement.position, placement.rotation,
        registry.get<CurrentOrder>(found->second).value, identity.purchase_type,
        carried ? carried->value : std::vector<CarriedObject>{}, identity.purchase_token,
        identity.barrage_source, identity.garrison_enabled, identity.controller_seat, identity.control};
}

std::vector<StandingPadChild> TacticalSession::pad_children() const {
    std::vector<StandingPadChild> children;
    for (const auto& [pad, state] : impl_->pads)
        if (state.constructed != invalid_entity_id)
            if (auto child = unit_state(state.constructed)) children.push_back({pad, std::move(*child)});
    return children;
}

TacticalSession::UnitComponents TacticalSession::unit_components(const EntityId unit) const noexcept {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) return {};
    const auto& registry = std::as_const(impl_->registry);
    const auto* health = registry.try_get<Health>(found->second);
    const auto* fighting = registry.try_get<Combat>(found->second);
    const auto* moving = registry.try_get<Motion>(found->second);
    const auto* able = registry.try_get<Abilities>(found->second);
    return {health != nullptr ? &health->value : nullptr, fighting != nullptr ? &fighting->value : nullptr,
        moving != nullptr ? &moving->value : nullptr, able != nullptr ? &able->value : nullptr};
}

std::vector<std::pair<std::uint64_t, EntityId>> TacticalSession::script_references() const {
    std::vector<std::pair<std::uint64_t, EntityId>> result;
    const auto& registry = std::as_const(impl_->registry);
    for (const auto& [id, handle] : impl_->handles) {
        const auto* view = registry.try_get<ScriptView>(handle);
        if (view != nullptr && view->value.identity != 0) result.emplace_back(view->value.identity, id);
    }
    std::sort(result.begin(), result.end());
    return result;
}
std::optional<PlayerId> TacticalSession::waiting_creation_owner(const std::uint64_t reference) const noexcept {
    for (const auto& entry : impl_->pending_creations) if (entry.payload.identity == reference) return entry.payload.owner;
    return std::nullopt;
}
bool TacticalSession::polls_every_waiting_creation(const PlayerId issuer, const std::span<const EntityId> references) const noexcept {
    if (references.empty()) return false;
    std::size_t matched = 0;
    for (const auto& entry : impl_->pending_creations) {
        if (entry.issuer != issuer) continue;
        if (matched == references.size() || references[matched] != entry.payload.identity) return false;
        ++matched;
    }
    return matched == references.size()
        && std::none_of(impl_->pending.begin(), impl_->pending.end(), [&](const auto& row) {
               const auto& command = row.second;
               if (std::holds_alternative<ScriptCreateObjectPayload>(command.payload)) return command.key.player_id == issuer;
               return std::holds_alternative<ScriptPollCreationsPayload>(command.payload)
                   && (command.key.player_id == issuer || std::any_of(command.units.begin(), command.units.end(), [&](const EntityId unit) {
                          return std::find(references.begin(), references.end(), unit) != references.end(); }));
           });
}
std::span<const Squadron> TacticalSession::squadrons() const noexcept { return impl_->squadrons; }
const FogCells* TacticalSession::fog_cells() const noexcept { return impl_->fog ? &*impl_->fog : nullptr; }
std::span<const Projectile> TacticalSession::projectiles() const noexcept { return impl_->projectiles; }

bool TacticalSession::request_projectile_explosion(const std::uint64_t id) {
    if (impl_->object_turn_running) return false;
    const auto found = std::lower_bound(impl_->projectiles.begin(), impl_->projectiles.end(), id,
        [](const Projectile& projectile, const std::uint64_t value) { return projectile.id < value; });
    if (found == impl_->projectiles.end() || found->id != id) return false;
    if (found->explosion_requested) return true;
    auto rows = impl_->projectiles.copy(); // the snapshot holds the old list
    rows[static_cast<std::size_t>(found - impl_->projectiles.begin())].explosion_requested = true;
    impl_->projectiles = std::move(rows);
    return true;
}

std::optional<DurabilityState> TacticalSession::durability_state(const EntityId unit) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) {
        return std::nullopt;
    }
    const auto* health = impl_->registry.try_get<Health>(found->second);
    return health != nullptr ? std::optional(health->value) : std::nullopt;
}

std::optional<TacticalSession::ScriptedDamagePreview> TacticalSession::preview_scripted_damage(const EntityId unit,
    const std::span<const ScriptedHit> hits) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) return std::nullopt;
    auto live = impl_->live_at(unit, found->second);
    if (!live.durability) return std::nullopt;
    const auto* profile = impl_->health_profile(live);
    if (profile == nullptr) return std::nullopt;
    impl_->refresh_damage_modes(live);
    ScriptedDamagePreview preview{*profile, *live.durability};
    const auto* rules = impl_->durability.damage ? &*impl_->durability.damage : nullptr;
    const bool own_flag = live.script_view && live.script_view->cannot_be_killed;
    // The same steps as the scripted-damage command's lane, on the copy: the hit the command builds, apply_hit under the
    // damage rules, else the raw damage with the cannot-be-killed rescue (SCK-01).
    for (const auto& scripted : hits) {
        if (preview.state.hull.raw() <= 0) break;
        if (!damage_target_valid(preview.profile, scripted.target)) continue; // the command rejects it (hardpoint_invalid)
        const bool cannot_be_killed = scripted.cannot_be_killed.value_or(own_flag);
        if (rules != nullptr) {
            Hit hit{scripted.amount, no_type_index, false, true, true, scripted.target};
            hit.take_damage_multiplier = live.take_damage_mode;
            hit.ability_armor = live.ability_armor;
            hit.target_cannot_be_killed = cannot_be_killed;
            if (impl_->land) hit.shield_stowed = impl_->land->shield_stowed(live.state);
            if (!apply_hit(preview.profile, *rules, preview.state, hit, impl_->completed_tick)) return std::nullopt;
        } else {
            const auto hull_before = preview.state.hull;
            const auto outcome = apply_damage(preview.profile, preview.state, scripted.target,
                scale_by_mode(scripted.amount, live.take_damage_mode));
            if (outcome.unit_destroyed && cannot_be_killed)
                preview.state.hull = std::max(hull_before, math::Fixed::from_raw(math::Fixed::scale));
        }
    }
    return preview;
}

std::optional<AbilityState> TacticalSession::ability_state(const EntityId unit) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) {
        return std::nullopt;
    }
    const auto* able = impl_->registry.try_get<Abilities>(found->second);
    return able != nullptr ? std::optional(able->value) : std::nullopt;
}

diagnostics::MemoryCapacity TacticalSession::memory_capacity() const {
    diagnostics::MemoryCapacity result;
    diagnostics::combat_capacity(result, "sim_combat", impl_->combat);
    result.vector("sim_gather", "handles", impl_->gather_scratch.handles);
    result.vector("sim_gather", "starts", impl_->gather_scratch.starts);
    result.vector("sim_gather", "crafts", impl_->gather_scratch.crafts);
    result.vector("sim_gather", "units", impl_->gather_scratch.units);
    result.vector("sim_projectiles", "flights", impl_->flight_buffer);
    return result;
}

TacticalSession::SlicedSearchUse TacticalSession::sliced_searches() const noexcept {
    SlicedSearchUse use;
    for (const auto& entry : impl_->searches) {
        ++use.searches;
        use.bytes += SpacePathService::held_bytes(entry.second.search);
    }
    return use;
}

std::optional<MotionState> TacticalSession::motion_state(const EntityId unit) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) {
        return std::nullopt;
    }
    const auto* moving = impl_->registry.try_get<Motion>(found->second);
    return moving != nullptr ? std::optional(moving->value) : std::nullopt;
}

std::optional<math::Fixed> TacticalSession::roll_degrees(const EntityId unit) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) {
        return std::nullopt;
    }
    const auto* moving = impl_->registry.try_get<Motion>(found->second);
    return moving != nullptr ? std::optional(moving->roll) : std::nullopt;
}

std::optional<CraftState> TacticalSession::craft_state(const EntityId craft) const {
    const auto found = impl_->crafts.find(craft);
    return found != impl_->crafts.end() ? std::optional(found->second) : std::nullopt;
}

std::optional<SquadronState> TacticalSession::squadron_state(const EntityId container) const {
    const auto found = impl_->minds.find(container);
    return found != impl_->minds.end() ? std::optional(found->second) : std::nullopt;
}

const SquadronState* TacticalSession::find_squadron_state(const EntityId container) const noexcept {
    const auto found = impl_->minds.find(container);
    return found != impl_->minds.end() ? &found->second : nullptr;
}

std::optional<CombatState> TacticalSession::combat_state(const EntityId unit) const {
    const auto found = impl_->handles.find(unit);
    if (found == impl_->handles.end()) {
        return std::nullopt;
    }
    const auto* fighting = impl_->registry.try_get<Combat>(found->second);
    return fighting != nullptr ? std::optional(fighting->value) : std::nullopt;
}

std::size_t TacticalSession::pending_command_count() const noexcept { return impl_->pending.size(); }

std::vector<PlayerCommand> TacticalSession::pending_commands() const {
    std::vector<PlayerCommand> commands;
    commands.reserve(impl_->pending.size());
    for (const auto& [key, command] : impl_->pending) commands.push_back(command);
    return commands;
}
std::vector<std::uint8_t> TacticalSession::canonical_state_bytes() const { return impl_->canonical_bytes(); }
std::vector<std::uint8_t> TacticalSession::canonical_state_bytes(const PartitionExecutor& executor) const {
    return impl_->canonical_bytes(executor);
}

std::string TacticalSession::state_sha256() const {
    return sim::sha256_hex(impl_->canonical_bytes());
}

std::shared_ptr<const TacticalSnapshot> TacticalSession::snapshot() const noexcept {
    return impl_->current_snapshot;
}

namespace {
// #10201: the keys of the call-ins that ran in a paused frame, plus those still marked for one.
std::vector<CommandKey> paused_frame_keys(const std::set<CommandKey>& ran, const std::set<CommandKey>& due) {
    std::vector<CommandKey> keys(ran.begin(), ran.end());
    keys.insert(keys.end(), due.begin(), due.end());
    std::sort(keys.begin(), keys.end());
    return keys;
}
// SAE-10 (#11456): the searched ticks that have run; a replay holds those of its later ticks too.
std::vector<SearchedTick> searched_before(const std::vector<SearchedTick>& ticks, const std::uint64_t end) {
    return {ticks.begin(), std::lower_bound(ticks.begin(), ticks.end(), end,
        [](const SearchedTick& entry, const std::uint64_t value) { return entry.tick < value; })};
}
} // namespace

TacticalReplay TacticalSession::record() const {
    // A call-in that ran in the paused frame of the completed tick is keyed to that tick, which has not run: the replay then
    // ends one tick later, as record_through_next_tick() does, so its commands stay below the final tick.
    const bool open = !impl_->paused_frame_ran.empty() && impl_->paused_frame_ran.rbegin()->tick >= impl_->completed_tick;
    TacticalReplay replay{initial_setup(), impl_->completed_tick + (open ? 1U : 0U), impl_->executed, impl_->object_turns_executed};
    replay.parking_transition = impl_->parking_transition;
    replay.turn_transition = impl_->turn_transition;
    replay.paused_frame = paused_frame_keys(impl_->paused_frame_ran, impl_->paused_frame_due);
    replay.searched_ticks = searched_before(impl_->searched_ticks, impl_->completed_tick);
    return replay;
}

std::span<const PlayerCommand> TacticalSession::executed_commands() const noexcept { return impl_->executed; }

// One tick's input for other peers. They run the AI and its reinforcement searches themselves, so it leaves searched_ticks out.
TacticalReplay TacticalSession::record_last_tick() const {
    TacticalReplay replay{initial_setup(), impl_->completed_tick, {}, {}};
    replay.parking_transition = impl_->parking_transition;
    replay.turn_transition = impl_->turn_transition;
    if (impl_->completed_tick == 0) return replay;
    const auto tick = impl_->completed_tick - 1;
    const auto commands = std::lower_bound(impl_->executed.begin(), impl_->executed.end(), tick,
        [](const auto& command, const auto value) { return command.key.tick < value; });
    const auto turns = std::lower_bound(impl_->object_turns_executed.begin(), impl_->object_turns_executed.end(), tick,
        [](const auto& turn, const auto value) { return turn.tick < value; });
    // #10201: a call-in that ran in the paused frame after this tick is keyed to the next one, not to this.
    const auto commands_end = std::lower_bound(commands, impl_->executed.end(), impl_->completed_tick,
        [](const auto& command, const auto value) { return command.key.tick < value; });
    replay.commands.assign(commands, commands_end);
    replay.object_turns.assign(turns, impl_->object_turns_executed.end());
    for (const auto& key : impl_->paused_frame_ran) if (key.tick >= tick && key.tick < impl_->completed_tick) replay.paused_frame.push_back(key);
    return replay;
}

TacticalReplay TacticalSession::record_through_next_tick() const {
    TacticalReplay replay{initial_setup(), impl_->completed_tick + 1, impl_->executed, impl_->object_turns_executed};
    replay.parking_transition = impl_->parking_transition;
    replay.turn_transition = impl_->turn_transition;
    // The next step executes the commands keyed to the completed tick, in the queue's canonical order.
    for (const auto& [key, command] : impl_->pending) {
        if (key.tick > impl_->completed_tick) break;
        replay.commands.push_back(command);
    }
    // #10201: the call-ins that ran in the paused frame of the completed tick sit in `executed`, ahead of the queue's commands
    // of that tick; the replay lists every command in key order.
    std::sort(replay.commands.begin(), replay.commands.end(),
        [](const PlayerCommand& a, const PlayerCommand& b) { return a.key < b.key; });
    replay.paused_frame = paused_frame_keys(impl_->paused_frame_ran, impl_->paused_frame_due);
    replay.searched_ticks = searched_before(impl_->searched_ticks, impl_->completed_tick);
    // The uses recorded for the next tick's seam; a provider's own uses exist only once that tick has run.
    for (const auto& [key, record] : impl_->object_turn_pending) {
        if (std::get<0>(key) > impl_->completed_tick) break;
        replay.object_turns.push_back(record);
    }
    return replay;
}

void TacticalSession::scramble_storage_for_testing() {
    const auto units = impl_->sorted_live();
    impl_->rebuild(units, true);
}

} // namespace eawr::sim::tactical
