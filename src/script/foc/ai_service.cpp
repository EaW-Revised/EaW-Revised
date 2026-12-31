#include "eawr/core/gc_profile.hpp"
#include "eawr/core/tick_profile.hpp"
#include "ai_engine_internal.hpp"
#include "galactic_ai_actions.hpp"
#include "galactic_ai_world.hpp"
#include "ai_learning.hpp"
#include "ai_script_evaluators.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"

#include <algorithm>
#include <iterator>
#include <bit>
#include <charconv>
#include <cmath>
#include <exception>
#include <limits>
#include <new>
#include <system_error>
#include <type_traits>

namespace eawr::script::foc::ai {

using namespace engine_internal;

namespace {
// The galactic goal functions of a player type's function sets, in order (GS-02). A set whose entry names no equation is
// skipped whole, as in retail (#4937).
std::vector<GoalFunctionEntry> galactic_goal_functions(const AiData& data, const PlayerType& type) {
    std::vector<GoalFunctionEntry> out;
    for (const auto& set : type.function_sets) {
        const auto functions = data.function_sets.find(set);
        if (functions == data.function_sets.end()) continue; // other-mode closure
        const auto unresolved = std::any_of(functions->second.begin(), functions->second.end(), [&](const auto& function) {
            const auto goal = data.goals.find(function.goal);
            return goal != data.goals.end() && goal->second.mode == "GALACTIC" && !data.equations.find(function.function);
        });
        if (unresolved) continue;
        for (const auto& function : functions->second) {
            const auto goal = data.goals.find(function.goal);
            if (goal == data.goals.end() || goal->second.mode != "GALACTIC") continue;
            GoalFunctionEntry entry;
            entry.goal = &goal->second; entry.goal_name = function.goal;
            entry.equation = data.equations.find(function.function); entry.equation_name = function.function;
            out.push_back(std::move(entry));
        }
    }
    return out;
}
} // namespace

// ---- The barrier steps ---------------------------------------------------------------------

core::Result<void> Engine::begin_galactic_barrier(const World& world, galactic_ai::Clocks clocks,
    authoritative::ScriptScheduler& scripts, std::uint64_t& sequence,
    std::span<const galactic_ai::PlayerSelection> selected, const sim::PartitionExecutor* executor) {
    const auto native_record_write = native_record_scope();
    native_records_changed(0, {29, 31});
    mark_native_state_changed();
    if (host_->ai_world.get() != &world || world.goal_mode() != "GALACTIC" || !world.available() ||
        clocks.synchronization > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return core::Result<void>::failure(
            detail::make_error(authoritative::codes::session_abort, "galactic AI barrier requires its available mode world and valid synchronization frame"));
    host_->view = world.view();
    if (!host_->view) return core::Result<void>::failure(detail::make_error(authoritative::codes::session_abort, "galactic AI has no completed view"));
    perception_executor_ = executor;
    frame_ = static_cast<std::int64_t>(clocks.synchronization);
    event_tick_ = scripts.completed_tick() + 1;
    sequence_ = sequence;
    scripts_ = &scripts;
    work_ = {};
    reset_producers();
    host_->clear_barrier_state();
    for (auto& event : events_) { event.key.tick = event_tick_; event.key.sequence = sequence_++; }
    if (!initialized_) {
        native_records_replaced();
        game_seed_ = static_cast<std::uint32_t>(host_->setup.seed);
        sync_.set_seed(game_seed_);
        for (const auto& selection : selected) {
            const auto type = data_.players.find(upper_case(selection.player_type));
            if (type == data_.players.end()) return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic AI selected player type is missing"));
            PlayerAi player;
            player.player = selection.player;
            player.type = &type->second;
            player.galactic = true;
            // S9-early: the identity-range slot is the player's position in the setup's player list; the
            // synchronized stream is seeded from (campaign seed, player ID).
            const auto position = std::find_if(host_->setup.players.begin(), host_->setup.players.end(),
                [&](const AiPlayer& entry) { return entry.player == selection.player; });
            if (position == host_->setup.players.end() || static_cast<std::size_t>(position - host_->setup.players.begin()) >= galactic_id_slots)
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic AI player has no identity slot"));
            player.slot = static_cast<std::uint32_t>(position - host_->setup.players.begin());
            player.sync.set_seed(galactic_stream_seed(game_seed_, selection.player));
            // A type that authors no adjustment for the chosen level (or names one that does not exist) plays on the dummy
            // adjustment, every multiplier 1, never a refusal (CGS-26).
            player.difficulty = ai::resolve_difficulty(data_, &type->second, selection.difficulty);
            player.functions = galactic_goal_functions(data_, type->second);
            players_.push_back(std::move(player));
        }
        std::sort(players_.begin(), players_.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        for (auto& player : players_) { build_targets(player); initialize_goals(player); }
        initialized_ = true;
        // S9a: the tokens every goal equation can read enter the world's shared table now; a pass never grows it.
        if (const auto* world_ptr = dynamic_cast<const GalacticWorld*>(host_->ai_world.get())) {
            std::vector<const Equation*> equations;
            for (const auto& player : players_) for (const auto& function : player.functions) equations.push_back(function.equation);
            world_ptr->freeze_perception_tokens(equations);
        }
    }
    // A barrier that failed before its commit leaves staged turns behind; none may reach this one.
    galactic_deferred_ = false;
    for (auto& player : players_) discard_effects(player);
    update_targets(); // identity/death reconciliation; WGA-79 does not sweep tokens.
    try { service_blocks(); service_taskforce_events(); }
    catch (const tactical_ai_detail::EvaluatorInfrastructureError&) { throw; }
    catch (const std::bad_alloc&) { throw; }
    catch (const std::system_error&) { throw; }
    catch (const std::exception& error) { native_provider_threw_ = true; return core::Result<void>::failure(detail::make_error(authoritative::codes::session_abort, error.what())); }
    sequence = sequence_;
    return core::Result<void>::success();
}

core::Result<void> Engine::apply_galactic_policy(tactical::PlayerId id, const galactic_ai::TemplatePolicy& policy) {
    const auto native_record_write = native_record_scope();
    native_records_changed(id, {1});
    mark_native_state_changed();
    auto* player = player_ai(id);
    if (galactic_provider_retired(id)) return core::Result<void>::success();
    if (!player || !player->galactic) return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic template has no initialized native player"));
    if (player->galactic_policy != policy) native_records_changed(id, {33});
    player->galactic_policy = policy;
    player->proposal_counts.clear();
    for (const auto& function : player->functions) {
        const auto found = policy.goal_types.find(function.goal_name);
        if (found != policy.goal_types.end() && found->second.value) ++player->proposal_counts[function.goal_name];
    }
    return core::Result<void>::success();
}

void Engine::release_goals(PlayerAi& player, authoritative::ScriptScheduler& scripts) {
    std::set<std::uint64_t> released;
    std::vector<std::uint64_t> plans;
    for (const auto& [plan_id, plan] : player.running) { plans.push_back(plan_id); released.insert(plan.goal); }
    for (const auto plan_id : plans) finish_plan(player, plan_id, scripts, true);
    for (auto& goal : player.active) if (!released.contains(goal.id)) release(player, goal);
    player.active.clear(); player.proposed.clear();
    player.proposal_blocks = 0; player.proposal_blockers.clear();
    player.proposal_counts.clear(); player.exclusion_counts.clear();
}

PlayerAi Engine::tactical_player(const AiPlayer& setup) const {
    const auto type = data_.players.find(upper_case(setup.player_type));
    PlayerAi player;
    player.player = setup.player;
    // GFS-A24: reuse the galactic stream mix; tactical identities stay in the ordered drain.
    player.sync.set_seed(galactic_stream_seed(game_seed_, setup.player));
    const auto admission = host_->setup.player_ai_start_ticks.find(setup.player);
    player.admission_pending = (admission != host_->setup.player_ai_start_ticks.end() && admission->second != 0)
        || host_->switch_pending.contains(setup.player); // WGS-136: its goals start at the switch
    player.type = &type->second;
    if (const auto& templates = ai::mode_templates(type->second, host_->setup.domain); !templates.empty()) {
        const auto found = data_.templates.find(templates.front());
        if (found != data_.templates.end()) player.mode_template = &found->second;
    }
    // WTA-46, WTA-47: the lobby slot's level picks the player type's adjustment entry; Normal is the default.
    player.difficulty = ai::resolve_difficulty(data_, &type->second, sim::tactical::to_string(setup.difficulty));
    // GS-02: the space goal functions of the player type's function sets, in order.
    for (const std::string& set : type->second.function_sets) {
        const auto functions = data_.function_sets.find(set);
        if (functions == data_.function_sets.end()) continue;
        for (const GoalFunction& function : functions->second) {
            const auto goal = data_.goals.find(function.goal);
            if (goal == data_.goals.end() || goal->second.mode != host_->ai_world->goal_mode()) continue;
            GoalFunctionEntry entry;
            entry.goal = &goal->second;
            entry.goal_name = function.goal;
            entry.equation = data_.equations.find(function.function);
            entry.equation_name = function.function;
            player.functions.push_back(std::move(entry));
        }
    }
    return player;
}

// WGS-136: called between a completed AI turn and publication of its orders. Discard unpublished gameplay
// orders, but keep the reservation ledger balanced (release_goals issues the matching refunds).
void Engine::replace_tactical_player(const AiPlayer& setup, authoritative::ScriptScheduler& scripts,
    std::set<std::uint64_t>& retired) {
    native_configuration_.clear();
    if (!initialized_) return;
    const auto native_record_write = native_record_scope();
    mark_native_state_changed();
    const auto id = setup.player;
    seat_enemies_.erase(id);
    if (auto* old = player_ai(id)) {
        for (const auto& [instance, plan] : old->plan_of_instance) retired.insert(instance);
        std::erase_if(orders_, [&](const auto& order) {
            if (retired.contains(order.issuer)) return true;
            if (order.verb == verb_credit_grant || order.verb == verb_reservation_debit || order.arguments.empty()) return false;
            const auto* owner = std::get_if<numeric::LuaNumber>(&order.arguments.front().data);
            return owner && *owner == real(id);
        });
        std::erase_if(events_, [&](const auto& event) { return retired.contains(event.target); });
        std::erase_if(pending_attach_, [&](const auto& pending) { return pending.player == id; });
        pad_open_requested_.erase(id);
        pad_open_pending_.erase(id);
        release_goals(*old, scripts);
        // All remaining tasks, positioning, order locks, learning and service deadlines belong to this instance.
        std::erase_if(players_, [&](const auto& row) { return row.player == id; });
        rebuild_runtime_index();
    }
    if (!setup.ai) return;
    auto fresh = tactical_player(setup);
    fresh.admission_pending = true;
    const auto at = std::lower_bound(players_.begin(), players_.end(), id,
        [](const PlayerAi& row, tactical::PlayerId key) { return row.player < key; });
    auto added = players_.insert(at, std::move(fresh));
    build_targets(*added);
}

void Engine::release_taken_controller(PlayerAi& player, authoritative::ScriptScheduler& scripts) {
    if (!host_->ai_controller_taken(player.player) || (player.running.empty() && player.active.empty() && player.proposed.empty())) return;
    const auto native_record_write = native_record_scope();
    native_records_changed(player.player, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 21, 22, 23, 24, 32, 33});
    native_records_changed(0, {29});
    mark_native_state_changed();
    release_goals(player, scripts);
}

core::Result<void> Engine::replace_galactic_player_type(tactical::PlayerId id, std::string_view type_name, std::string_view level,
    authoritative::ScriptScheduler& scripts) {
    const auto native_record_write = native_record_scope();
    auto* player = player_ai(id);
    if (!player || !player->galactic) return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "player type replacement has no initialized native player"));
    const auto type = data_.players.find(upper_case(std::string(type_name)));
    if (type == data_.players.end()) return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "player type replacement names an unknown galactic AI type"));
    native_records_changed(id, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 21, 22, 23, 24, 32, 33});
    native_records_changed(0, {29});
    mark_native_state_changed();
    // The old instance's work ends the way a plan's own end does: every running plan is abandoned (finish_plan releases its goal,
    // task forces, blocks, reservations, pad claims and refunds its funds, and stages its script's removal). The goals that held a
    // plan were released there; the rest release here.
    release_goals(*player, scripts);
    // The controller is new: no learning, no template policy, nothing due yet.
    player->activations.clear(); player->goal_outcomes.clear(); player->plan_outcomes.clear(); player->plan_success.clear();
    player->goal_success.clear(); player->unit_survival.clear(); player->target_goal_success.clear(); player->target_plan_success.clear();
    player->galactic_policy = {};
    player->next_goal = player->next_planning = player->next_execution = player->next_learning = 0;
    player->sleep_frames = 0; player->nontrivial = 0; player->next_function = 0; player->next_target = 0; player->maintenance_due = false;
    player->type = &type->second;
    player->difficulty = ai::resolve_difficulty(data_, &type->second, level);
    player->functions = galactic_goal_functions(data_, type->second);
    initialize_goals(*player);
    // The new type's equations read perception tokens the first barrier's table may not hold: intern them here, in the serial gap
    // (a token met later in a pass would live in its reader's shard only).
    if (const auto* world_ptr = dynamic_cast<const GalacticWorld*>(host_->ai_world.get())) {
        std::vector<const Equation*> equations;
        for (const auto& function : player->functions) equations.push_back(function.equation);
        world_ptr->freeze_perception_tokens(equations);
    }
    // The player's free store script (the old type's own) and any event still addressed to one of its chains.
    for (const auto instance : scripts.instances())
        if (instance == id)
            if (auto removed = scripts.remove_instance(instance); !removed) return removed;
    std::erase_if(events_, [&](const auto& event) { return galactic_chain_owner(event.target) == id; });
    return core::Result<void>::success();
}

void Engine::set_galactic_funding(std::shared_ptr<galactic_ai::Funding> funding) {
    const auto native_record_write = native_record_scope();
    mark_native_state_changed();
    for (auto& player : players_) if (player.galactic) player.galactic_funding = funding;
}

core::Result<void> Engine::service_galactic_system(tactical::PlayerId id, galactic_ai::Service service,
    authoritative::ScriptScheduler& scripts, std::uint64_t& sequence) {
    const auto native_record_scope_outer = native_record_scope(); // unstaged: publishes after the turn's commit
    auto* player = player_ai(id);
    if (!player || !player->galactic) return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic service has no native player"));
    // S9a: the whole service is one player turn. Everything it writes to engine-wide state stages in the
    // player's effects; plan attachment (a scheduler boundary) settles after the turn body.
    const auto served = [&]() -> core::Result<void> {
        const TurnScope turn(*this, *player, true);
        const auto native_record_write = native_record_scope();
        mark_native_state_changed();
        switch (service) {
        case galactic_ai::Service::goals:
            if (!galactic_selection_ || !player->galactic_funding || !player->galactic_funding->ledger(id))
                return core::Result<void>::failure(detail::make_error(authoritative::codes::missing_api,
                    "galactic goal service requires selector facts and initialized funding"));
            try { service_goals(*player); }
            catch (const tactical_ai_detail::EvaluatorInfrastructureError&) { throw; }
            catch (const std::bad_alloc&) { throw; }
            catch (const std::system_error&) { throw; }
            catch (const std::exception& error) { native_provider_threw_ = true; return core::Result<void>::failure(detail::make_error(
                authoritative::codes::session_abort, error.what())); }
            break;
        case galactic_ai::Service::planning:
            if (auto serviced = service_plans(*player, scripts, sequence_); !serviced) return serviced;
            break;
        case galactic_ai::Service::learning:
            native_records_changed(id, {5, 6, 7, 8, 9, 10, 11, 12});
            learning::sweep(*player, frame_);
            break;
        case galactic_ai::Service::execution:
            if (!host_->galactic_execution || !galactic_selection_ || !galactic_build_observer_)
                return core::Result<void>::failure(detail::make_error(authoritative::codes::missing_api,
                    "galactic execution requires native actions, selector facts and the producer completion owner"));
            try { service_execution(*player); }
            catch (const tactical_ai_detail::EvaluatorInfrastructureError&) { throw; }
            catch (const std::bad_alloc&) { throw; }
            catch (const std::system_error&) { throw; }
            catch (const std::exception& error) { native_provider_threw_ = true; return core::Result<void>::failure(detail::make_error(
                authoritative::codes::session_abort, error.what())); }
            break;
        default: break; // perception only rearms; templates are applied by Manager.
        }
        return core::Result<void>::success();
    }();
    if (!served) { discard_effects(*player); return served; }
    if (service == galactic_ai::Service::goals) {
        if (auto attached = settle_galactic_attaches(*player, scripts); !attached) { discard_effects(*player); return attached; }
    }
    if (!galactic_deferred_) {
        if (auto committed = commit_effects(scripts); !committed) return committed;
    }
    sequence = sequence_;
    return core::Result<void>::success();
}

// S9a: plan attachment creates scheduler instances and indexes the new rows engine-wide, so it is the serial
// boundary of a player's goal service. The turn queued its intents; they settle here, in queue order, before
// the same player's planning service can look for the plans.
core::Result<void> Engine::settle_galactic_attaches(PlayerAi& player, authoritative::ScriptScheduler& scripts) {
    auto intents = std::move(player.effects.attaches);
    player.effects.attaches.clear();
    if (intents.empty()) return core::Result<void>::success();
    gc_profile::Scope profile_scope(gc_profile::Phase::goal_attach);
    const BoundaryScope boundary;
    for (const PendingAttach& intent : intents) {
        Goal* goal = find_goal(player, intent.goal);
        if (goal == nullptr || goal->finished || goal->plan != 0 || !goal->potential) continue;
        if (auto attached = attach_plan(player, *goal, scripts, sequence_); !attached) {
            goal->finished = true;
            release(player, *goal);
        }
    }
    return core::Result<void>::success();
}

core::Result<void> Engine::commit_galactic_events(authoritative::ScriptScheduler& scripts, std::uint64_t& sequence) {
    const auto native_record_write = native_record_scope();
    native_records_changed(0, {29});
    mark_native_state_changed();
    galactic_deferred_ = false;
    if (auto committed = commit_effects(scripts); !committed) return committed;
    if (auto attached = drain_attaches(scripts, sequence_); !attached) return attached;
    for (auto& event : events_) if (auto posted = scripts.submit_event(std::move(event)); !posted) return posted;
    events_.clear();
    sequence = sequence_;
    return core::Result<void>::success();
}

core::Result<void> Engine::before_service(const World& world,
    authoritative::ScriptScheduler& scripts, std::uint64_t& sequence,
    const sim::PartitionExecutor* executor, const ExecutionHook& execution_hook) {
    const auto native_record_write = native_record_scope();
    core::tick_profile::Scope tail("serial.ai.tail");
    struct StationReset final {
        decltype(station_levels_)& levels;
        decltype(pad_inputs_)& pads;
        ~StationReset() { levels.reset(); pads.reset(); }
    } station_reset{station_levels_, pad_inputs_};
    struct InputReset final {
        Engine& engine;
        ~InputReset() {
            engine.player_inputs_active_ = false;
            engine.report_inputs();
            engine.report_effects();
        }
    } input_reset{*this};
    // A turn that unwound left its effects uncommitted: nothing may leak into a later barrier.
    struct EffectReset final {
        Engine& engine;
        ~EffectReset() {
            if (std::uncaught_exceptions() == 0) return;
            for (auto& player : engine.players_) { player.effects = PlayerEffects{}; player.effects.owner = player.player; }
        }
    } effect_reset{*this};
    input_counts_ = {};
    effect_tick_ = {};
    player_inputs_active_ = false;
    const auto timed = [](const std::string_view name, auto&& run) {
        core::tick_profile::Scope scope(name);
        return run();
    };
    mark_native_state_changed();
    if (host_->ai_world.get() != &world) return core::Result<void>::failure(detail::make_error(
        authoritative::codes::session_abort, "AI barrier world does not match its host"));
    host_->view = world.view();
    if (!host_->view) return core::Result<void>::failure(detail::make_error(
        authoritative::codes::session_abort, "AI barrier world has no completed view"));
    input_counts_.view_rows = host_->view->units.size();
    const auto preparation = grid_.prepare(executor, *host_, *host_->view);
    perception_executor_ = executor;
    host_->clear_barrier_state(); // preceding commands are now in the authoritative snapshot
    frame_ = static_cast<std::int64_t>(world.completed_tick());
    event_tick_ = scripts.completed_tick() + 1;
    sequence_ = sequence;
    scripts_ = &scripts;
    // Direct pad builds can emit callbacks after Lua has serviced this tick.
    // Retain them and assign fresh keys alongside this barrier's engine events.
    for (auto& event : events_) {
        event.key.tick = event_tick_;
        event.key.sequence = sequence_++;
    }
    work_ = TickCost{};
    reset_producers();
    if (!initialized_) {
        initialized_ = true;
        game_seed_ = static_cast<std::uint32_t>(host_->setup.seed);
        sync_.set_seed(game_seed_);
        if (host_->setup.bounds) {
            // PG-01: fog cells of DesiredSpaceFOWCellSize, threat cells of
            // AI_FogCellsPerThreatCell fog cells, both rounded up.
            const AiBounds& bounds = *host_->setup.bounds;
            const std::int64_t per = data_.constants.fog_cells_per_threat_cell;
            const auto threat_cells = [&](std::int64_t fog_cells) {
                return static_cast<std::int32_t>((fog_cells + per - 1) / per);
            };
            const auto cells = [&](Real extent) {
                const Real fog = to_single(extent / data_.constants.fog_cell_size);
                std::int64_t count = truncate(fog);
                if (real(count) < fog) ++count;
                return threat_cells(count);
            };
            // The threat grid is sized from the fog grid the session built: on land that is DesiredLandFOWCellSize cells
            // (clamped like the fog grid), not the space constant, so the fog row / k stamp lands on the grid's own cells.
            // Space keeps the space constant over the declared extents.
            const tactical::FogCells* land_fog =
                host_->setup.domain == tactical::BattleDomain::land && host_->world != nullptr ? host_->world->fog_cells() : nullptr;
            if (land_fog != nullptr) {
                // #6942: the grid's box is the land fog rectangle (terrain origin, width x spacing by height x spacing), so a
                // position read and the index-placed last-seen stamp name the same threat cell. setup.bounds stays the box of
                // the point clamp, the ambush walk and the CELL regions. A reading: no retail evidence was read for the box.
                const tactical::FogRules& rules = land_fog->rules();
                const std::int64_t wide = static_cast<std::int64_t>(rules.cells_wide) * rules.cell_size.raw();
                const std::int64_t tall = static_cast<std::int64_t>(rules.cells_tall) * rules.cell_size.raw();
                const AiBounds rectangle{numeric::from_fixed(rules.map_left), numeric::from_fixed(rules.map_top),
                    numeric::from_fixed(math::Fixed::from_raw(rules.map_left.raw() + wide)),
                    numeric::from_fixed(math::Fixed::from_raw(rules.map_top.raw() - tall))};
                grid_.partition(rectangle, threat_cells(rules.cells_wide), threat_cells(rules.cells_tall), data_.constants);
            } else {
                grid_.partition(bounds, cells(bounds.right - bounds.left), cells(bounds.top - bounds.bottom), data_.constants);
            }
            grid_.map_zones(land_zones(*host_));
        }
        for (const AiPlayer& setup : host_->setup.players) {
            if (!setup.ai || setup.player_type.empty()) continue;
            const auto type = data_.players.find(upper_case(setup.player_type));
            if (type == data_.players.end()) continue;
            players_.push_back(tactical_player(setup));
        }
        std::sort(players_.begin(), players_.end(), [](const PlayerAi& a, const PlayerAi& b) { return a.player < b.player; });
        for (PlayerAi& player : players_) {
            build_targets(player);
            initialize_goals(player);
            // PE-06: before the AI's enabled check, as the first service of a player's AI manager does.
            if (!player.galactic && !player.admission_pending) choose_enemy(player);
        }
        // A human seat with an AI player type makes the same choice at the same moment. It gets no engine player, so no service.
        for (const AiPlayer& seat : host_->setup.players)
            if (seat.profile && !seat.ai) seat_enemies_.emplace(seat.player, first_enemy(seat.player));
    }
    // PE-25: fog cells fully fog out whether or not the AI is held.
    timed("serial.ai.fog-sweep", [&] { grid_.observe_fog(*host_, frame_); });
    // FD-72 / FC-76: initialize under suspension without servicing deadlines.
    // SCH-02 / FD-73: anchor phases at the first enabled turn, and pause their
    // remaining offsets during later holds. Faithful deadlines stay unphased.
    if (staggered()) staggered_clock_.visit(static_cast<std::uint64_t>(frame_), host_->ai_suspended);
    if (host_->ai_suspended) {
        service_target_owners(); // the battle names a change in its own tick only; the script hears of it after the hold
        sequence = sequence_;
        return core::Result<void>::success();
    }
    const auto service_frame = staggered()
        ? static_cast<std::int64_t>(staggered_clock_.enabled_frame(static_cast<std::uint64_t>(frame_))) : frame_;
    if (staggered() && !staggered_seeded_) {
        const std::int64_t period = next_frame(0, to_single(real(1) / real(10)));
        for (std::size_t index = 0; index < players_.size(); ++index) {
            PlayerAi& player = players_[index];
            player.phase = static_cast<std::int64_t>(index);
            player.next_goal = service_frame + player.phase;
            player.next_planning = player.next_execution = player.next_learning = service_frame + player.phase % period;
        }
        staggered_seeded_ = true;
    }
    for (auto& player : players_) timed("serial.ai.purchases", [&] { observe_purchases(player, world); }); // before plan abandonment
    timed("serial.ai.damage", [&] { track_damage(world); });
    timed("serial.ai.point-defence", [&] { service_point_defence(); });
    timed("serial.ai.corrupt-systems", [&] { service_corrupt_systems(); });
    timed("serial.ai.threat-grid", [&] { grid_.service(*host_->view, *host_, frame_); });
    timed("serial.ai.targets", [&] { update_targets(); });
    timed("serial.ai.blocks", [&] { service_blocks(); });
    timed("serial.ai.attack-positioning", [&] { service_attack_positioning(); });
    timed("serial.ai.order-locks", [&] { service_order_locks(); });
    timed("serial.ai.taskforce-events", [&] { service_taskforce_events(); });
    if (!players_.empty()) timed("serial.ai.station-inputs", [&] { prepare_station_levels(executor); });
    if (!players_.empty()) timed("serial.ai.threat-inputs", [&] { grid_.prepare_contributions(); });
    if (!players_.empty()) {
        timed("serial.ai.producer-inputs", [&] { prepare_producers(executor); });
        timed("serial.ai.pad-inputs", [&] { prepare_pad_inputs(executor); });
    }
    player_inputs_active_ = true;
    // WTA-01/02 hook for one player's turn: the sequential pass hands it the live counter and the scheduler,
    // a deferred turn stages the events and journal rows for the commit.
    const auto run_hook = [&](const tactical::PlayerId id) -> core::Result<void> {
        if (auto* turn = staged()) {
            std::uint64_t provisional = 0;
            ExecutionEffects effects{provisional,
                [turn](authoritative::ScriptEvent event) {
                    turn->scheduler.push_back(PlayerEffects::SchedulerEvent{std::move(event), true});
                    return core::Result<void>::success();
                },
                [this](PlanEvent row) { journal_plan(std::move(row)); }};
            return execution_hook(id, effects);
        }
        ExecutionEffects effects{sequence_,
            [&scripts](authoritative::ScriptEvent event) { return scripts.submit_event(std::move(event)); },
            [this](PlanEvent row) { journal_plan(std::move(row)); }};
        return execution_hook(id, effects);
    };
    // S-T3b: staggered turns stage only for tactical players; a galactic player in the same loop would write
    // directly ahead of the earlier players' commits.
    if (staggered() && std::any_of(players_.begin(), players_.end(),
        [&](const PlayerAi& other) { return other.galactic != players_.front().galactic; }))
        throw std::logic_error("AI player turns mix tactical and galactic players");
    // A failing turn ends the loop; the effects staged so far commit after it, unbound, and its error follows.
    std::optional<core::Diagnostic> turn_failure;
    for (PlayerAi& player : players_) {
        if (turn_failure) break;
        if (!host_->ai_admitted(player.player)) {
            const TurnScope turn(*this, player);
            release_taken_controller(player, scripts);
            continue;
        }
        // S-T3b: this player's writes to engine-wide state stage in its effects until the commit below.
        const TurnScope turn(*this, player);
        if (staggered() && !player.galactic && staged() != &player.effects)
            throw std::logic_error("AI tactical turn is not bound to its effects");
        if (!player.galactic && !player.enemy_chosen) choose_enemy(player);
        if (player.admission_pending) {
            initialize_goals(player);
            player.admission_pending = false;
        }
        AiServiceEvent served{static_cast<std::uint64_t>(frame_), player.player, false, false, false};
        if (player.next_goal <= service_frame) {
            // GS-01: the goal system's delay is 0: every frame.
            player.next_goal = next_frame(service_frame, Real{});
            served.goals = true;
            timed("serial.ai.goals", [&] { service_goals(player); });
        }
        if (player.next_planning <= service_frame) {
            player.next_planning = next_frame(service_frame, to_single(real(1) / real(10)));
            served.planning = true;
            if (auto serviced = timed("serial.ai.plans", [&] { return service_plans(player, scripts, sequence_); }); !serviced) {
                turn_failure = serviced.error();
                continue;
            }
        }
        if (player.next_execution <= service_frame) {
            player.next_execution = next_frame(service_frame, to_single(real(1) / real(10)));
            served.execution = true;
            // WTA-01/02: the execution service runs the freestore's service tests, then the build tasks.
            if (execution_hook && !player.galactic) {
                if (auto tested = timed("serial.ai.freestore", [&] { return run_hook(player.player); }); !tested) {
                    turn_failure = tested.error();
                    continue;
                }
            }
            timed("serial.ai.execution", [&] { service_execution(player); });
        }
        if (host_->setup.journal && (served.goals || served.planning || served.execution)) {
            journal_service(served);
        }
        if (player.next_learning <= service_frame) {
            // WGA-211/216: one rearm, then the sourced prefix sweep.
            player.next_learning = next_frame(service_frame, real(10));
            timed("serial.ai.learning", [&] { learning::sweep(player, frame_); });
        }
    }
    player_inputs_active_ = false;
    // The serial boundary after the player loop: the turns' effects, applied in ascending player order.
    // An earlier player's staged submit that fails at the commit precedes the turn failure, as it did sequentially.
    if (auto committed = timed("serial.ai.commit", [&] { return commit_effects(scripts); }); !committed) return committed;
    if (turn_failure) return core::Result<void>::failure(*turn_failure);
    if (auto attached = timed("serial.ai.attaches", [&] { return drain_attaches(scripts, sequence_); }); !attached) return attached;
    work_.plans_deferred = static_cast<std::uint32_t>(pending_attach_.size());
    for (ScriptEvent& event : events_) {
        if (auto submitted = scripts.submit_event(std::move(event)); !submitted) return submitted;
    }
    events_.clear();
    sequence = sequence_;
    return core::Result<void>::success();
}

void Engine::commit_global_values(authoritative::ServiceReport& report, std::size_t retained_limit) {
    const auto byte_limit = std::min(retained_limit, galactic_ai::global_value_max_retained_bytes);
    const auto native_record_write = native_record_scope();
    if (std::none_of(report.commands.begin(), report.commands.end(), [](const auto& command) {
            return command.verb == authoritative::global_value_command;
        })) return;
    // Sum once per ordered batch. A record contains the framed key twice,
    // then its numeric word or tagged scalar; no payload copies are needed.
    const auto row_bytes = [](const std::string& key, const GlobalScalar& scalar) {
        const auto payload = std::visit([](const auto& part) -> std::size_t {
            using T = std::decay_t<decltype(part)>;
            if constexpr (std::is_same_v<T, std::string>) return 9 + part.size();
            else if constexpr (std::is_same_v<T, authoritative::GlobalTable>) return 9 + part.encoded.size();
            else if constexpr (std::is_same_v<T, bool>) return 10;
            else return 8;
        }, scalar);
        return 2 * (8 + key.size()) + payload;
    };
    std::size_t retained{};
    for (const auto& [key, scalar] : globals_) retained += row_bytes(key, scalar);
    // Retained native rows conservatively cover the checkpoint's other fields.
    // Admission must happen before dirtying records or changing the live map.
    const auto native_bytes = native_records_enabled_ ? native_records_.byte_size() : 0;
    const auto other_bytes = native_bytes > retained ? native_bytes - retained : 0;
    // The canonical archive shares one collection-node quota across every
    // native collection. Count its field inventory once, without payload bytes.
    const auto nodes = native_collection_nodes();
    const auto other_nodes = nodes >= globals_.size() ? nodes - globals_.size() : nodes;
    std::erase_if(report.commands, [&](const authoritative::ScriptCommand& command) {
        if (command.verb != authoritative::global_value_command) return false;
        const auto& args = command.arguments;
        const auto* key = args.empty() ? nullptr : std::get_if<std::string>(&args[0].data);
        if (!key) return true;
        const auto note = [&](std::string message) {
            core::LoadNote row;
            row.code = "EAWR-LOAD-1400";
            row.object = std::to_string(command.issuer);
            row.action = core::LoadAction::runtime_degraded;
            row.phase = core::LoadPhase::runtime;
            row.diagnostic_code = std::string(authoritative::codes::unsupported_api);
            row.message = std::move(message);
            row.effective_value = "GlobalValue write refused; prior registry preserved";
            report.load_notes.push_back(std::move(row));
        };
        if (args.size() != 2) { note("GlobalValue.Set table holding engine objects ignored (L-55)"); return true; }
        const auto old = globals_.find(*key);
        const bool deleting = std::holds_alternative<std::monostate>(args[1].data);
        const auto old_bytes = old == globals_.end() ? 0 : row_bytes(old->first, old->second);
        const auto* text = std::get_if<std::string>(&args[1].data);
        const auto* number = std::get_if<Real>(&args[1].data);
        const auto* boolean = std::get_if<bool>(&args[1].data);
        std::optional<authoritative::GlobalTable> table;
        if (const auto* list = std::get_if<authoritative::ValueList>(&args[1].data)) table = authoritative::encode_global_table(*list);
        if (!deleting && !text && !number && !boolean && !table) {
            note("GlobalValue.Set unsupported value ignored; registry unchanged (L-55)"); return true;
        }
        if (!deleting && (key->size() > galactic_ai::native_state_max_text_bytes
                || (text && text->size() > galactic_ai::native_state_max_text_bytes)
                || (table && table->encoded.size() > galactic_ai::native_state_max_text_bytes))) {
            note("GlobalValue.Set refused by project archive quotas; registry unchanged (L-55)"); return true;
        }
        const auto payload = text ? 9 + text->size() : table ? 9 + table->encoded.size() : boolean ? std::size_t{10} : std::size_t{8};
        const auto added_bytes = deleting ? 0 : 2 * (8 + key->size()) + payload;
        const auto remaining = retained - old_bytes;
        const auto count = globals_.size() + (!deleting && old == globals_.end() ? 1U : 0U);
        if (!deleting && (count > galactic_ai::native_state_max_rows
                || other_nodes > galactic_ai::native_state_max_nodes
                || count > galactic_ai::native_state_max_nodes - other_nodes
                || other_bytes > byte_limit
                || remaining > byte_limit - other_bytes
                || added_bytes > byte_limit - other_bytes - remaining)) {
            note("GlobalValue.Set refused by project archive quotas; registry unchanged (L-55)"); return true;
        }
        retained = remaining + added_bytes;
        native_records_changed(0, {27});
        mark_native_state_changed();
        if (deleting) globals_.erase(*key);
        else if (number) globals_[*key] = *number;
        else if (text) globals_[*key] = *text;
        else if (boolean) globals_[*key] = *boolean;
        else if (table) globals_[*key] = std::move(*table);
        if (deleting) global_writes_.emplace_back(*key, std::nullopt);
        else global_writes_.emplace_back(*key, globals_.at(*key));
        return true;
    });
}

core::Result<void> Engine::after_service(authoritative::ServiceReport& report) {
    const auto native_record_write = native_record_scope();
    commit_global_values(report);
    std::move(staged_global_notes_.begin(), staged_global_notes_.end(), std::back_inserter(report.load_notes));
    staged_global_notes_.clear();
    mark_native_state_changed();
    // The Lua cost of the tick (#449 budget).
    TickCost cost = work_;
    cost.tick = report.tick;
    for (const authoritative::InstanceLoad& load : report.loads) {
        if (load.instance >= first_object_instance) continue;
        if (load.instance >= first_plan_instance) {
            cost.plans += load.instructions;
            ++cost.plan_instances;
        } else {
            cost.freestore += load.instructions;
            ++cost.freestore_runs;
        }
    }
    if (native_phase_) native_phase_->cost_reports.push_back(cost);
    else append_ai_diagnostic(costs_, costs_dropped_, cost);
    if (host_->setup.journal) {
        host_->setup.journal->append_cost(AiTickCost{cost.tick, cost.freestore, cost.plans, cost.plan_instances,
            cost.goals_evaluated, cost.maintenances, cost.plans_attached, cost.plans_deferred, cost.plans_pumped,
            cost.freestore_runs, cost.reinforcement_candidates, cost.reinforcement_search_ns});
        if (script_evaluators_) {
            const auto& stats = script_evaluators_->stats();
            host_->setup.journal->set_evaluators(AiEvaluatorStats{stats.calls, stats.memo_hits, stats.failures, stats.loaded, stats.instructions});
        }
        for (const auto& diagnostic : report.diagnostics) {
            const Plan* source = plan_of_instance(diagnostic.instance);
            host_->setup.journal->append_plan(PlanEvent{diagnostic.tick, source ? source->player : 0U,
                source ? plans_[source->definition].name : std::string{}, {},
                "INSTANCE_" + std::to_string(diagnostic.instance), "script_diagnostic",
                diagnostic.code + " thread " + std::to_string(diagnostic.thread) + " " + diagnostic.message});
        }
    }
    for (const std::uint64_t removed : report.removed_instances) {
        if (auto* plan = mutable_plan_of_instance(removed)) {
            native_record_changed(plan->player, 22, plan->id);
            plan->exited = true;
        }
    }
    std::vector<authoritative::ScriptCommand> kept;
    kept.reserve(report.commands.size());
    for (authoritative::ScriptCommand& command : report.commands) {
        select_native_fault_context(static_cast<tactical::PlayerId>(galactic_chain_owner(command.issuer)));
        if (command.verb == verb_story_plot) {
            // WST-56: a Lua edit of a story plot, committed to the plot engine in command order.
            if (auto why = commit_story_plot(*host_, command); !why.empty()) {
                core::LoadNote note; note.code = "EAWR-LOAD-1400";
                note.object = "Get_Story_Plot:" + (command.arguments.size() > 1 ? text_of(command.arguments[1]) : std::string{});
                note.tag = "Get_Story_Plot"; note.phase = core::LoadPhase::runtime;
                note.action = core::LoadAction::runtime_degraded;
                note.diagnostic_code = std::string(authoritative::codes::unsupported_api);
                note.message = "story plot request not applied: " + why;
                report.load_notes.push_back(std::move(note));
            }
            continue;
        }
        if (command.verb != verb_ai) {
            // U-05: direct object-script orders replace the retained positioning destination too.
            if ((command.verb == verb_move || command.verb == verb_face || command.verb == verb_attack_move || command.verb == verb_guard
                    || command.verb == verb_attack) && command.arguments.size() > 1) {
                if (const auto unit = handle_id(command.arguments[1], handle_game_object)) {
                    if (auto* retained = positioning(*unit))
                        retained->target = sim::invalid_entity_id;
                }
            }
            if (host_->setup.journal && command.verb == verb_special_fire && command.arguments.size() == 4) {
                const Plan* source = plan_of_instance(command.issuer);
                const auto owner = number_of(command.arguments[0]);
                const auto unit = handle_id(command.arguments[1], handle_game_object);
                const auto target = handle_id(command.arguments[2], handle_game_object);
                const auto admission = number_of(command.arguments[3]);
                if (owner && unit && target && admission) record(source, static_cast<tactical::PlayerId>(truncate(*owner)),
                    "special_fire", "unit " + std::to_string(*unit) + " target " + std::to_string(*target) +
                    " admission " + std::to_string(truncate(*admission)));
            }
            if (host_->setup.journal && command.verb == verb_tactical_superweapon && command.arguments.size() == 3) {
                const Plan* source = plan_of_instance(command.issuer);
                const auto owner = number_of(command.arguments[0]);
                const auto unit = handle_id(command.arguments[1], handle_game_object);
                const auto stage = number_of(command.arguments[2]);
                if (owner && unit && stage) record(source, static_cast<tactical::PlayerId>(truncate(*owner)),
                    "tsw_request", "unit " + std::to_string(*unit) + " stage " + std::to_string(truncate(*stage)));
            }
            if (host_->setup.journal && command.verb == verb_ability) {
                const Plan* source = plan_of_instance(command.issuer);
                const auto owner = command.arguments.empty() ? std::nullopt : number_of(command.arguments[0]);
                std::string detail = "issuer " + std::to_string(command.issuer);
                if (command.arguments.size() == 4) {
                    const auto unit = handle_id(command.arguments[1], handle_game_object);
                    const auto kind = number_of(command.arguments[2]);
                    const auto action = number_of(command.arguments[3]);
                    if (unit && kind && action) detail += " unit " + std::to_string(*unit)
                        + " ability " + std::to_string(truncate(*kind)) + " action " + std::to_string(truncate(*action));
                }
                record(source, source != nullptr ? source->player :
                    (owner ? static_cast<tactical::PlayerId>(truncate(*owner)) : 0U), "ability", std::move(detail));
            }
            kept.push_back(std::move(command));
            continue;
        }
        const ValueList& arguments = command.arguments;
        const std::string operation = arguments.empty() ? std::string() : text_of(arguments[0]);
        const auto tf_id = arguments.size() > 1 ? handle_id(arguments[1], handle_taskforce) : std::nullopt;
        if (operation == "lock_orders" && arguments.size() == 2) {
            // WTA-24 (L-57): the lock of a unit's current movement. It needs no plan: an object script calls it too. A
            // unit that is gone, not an AI player's, immobile or locked by an earlier command of this commit is skipped.
            if (const auto unit = handle_id(arguments[1], handle_game_object);
                unit && order_lock_check(*unit) == OrderLockCheck::ok) {
                const ViewUnit* actor = host_->view->find(*unit);
                if (actor != nullptr && actor->craft) actor = host_->view->find(actor->squadron);
                // The lock exists only once this ordered commit runs: a service report that is dropped or fails before
                // its commit leaves no lock behind, and the lock is plain per-player state, saved with the engine.
                if (auto* owner = actor != nullptr ? player_ai(actor->owner) : nullptr)
                    owner->order_locks.emplace(actor->id, OrderLock{frame_});
            }
            continue;
        }
        if (operation == "new_orders" && arguments.size() == 2) {
            // EX-31: an object's own movement order, from any script, takes it out of its movement blocks.
            if (const auto unit = handle_id(arguments[1], handle_game_object)) new_orders(*unit);
            continue;
        }
        if (operation == "galactic_assembled" && arguments.size() == 3) {
            // WST-98: Assemble_Fleet merged these fleets into another one. It needs no plan: any script of the AI calls it.
            const auto fleet = handle_id(arguments[1], handle_game_object);
            const auto* merged = std::get_if<std::vector<Value>>(&arguments[2].data);
            if (!fleet || !merged) continue;
            for (const auto& [id, force] : ordered_runtime(&PlayerAi::taskforces)) {
                if (!force->galactic_fleet || std::none_of(merged->begin(), merged->end(), [&](const Value& gone) {
                        return handle_id(gone, handle_game_object) == force->galactic_fleet; })) continue;
                force->galactic_fleet = *fleet;
                if (const auto* running = this->plan(force->plan); running && !running->exited && !force->units.empty())
                    emit_call(*running, *force, "Fleet_Destroyed", {});
                native_record_changed(native_all_players, 21, id);
                mark_native_state_changed();
            }
            continue;
        }
        Plan* plan = mutable_plan_of_instance(command.issuer);
        if (plan == nullptr) continue;
        PlayerAi* player = player_ai(plan->player);
        if (player == nullptr) continue;
        auto taskforces_ = all_taskforces();
        auto blocks_ = all_blocks();
        auto tf = tf_id ? taskforces_.find(*tf_id) : taskforces_.end();
        const std::uint64_t id = block_id(command.issuer, command.sequence);
        if (operation == "galactic_desire_poll" && arguments.size() == 3 && player->galactic) {
            const auto requested = handle_id(arguments[1], handle_block);
            const auto* state = requested ? block(*requested) : nullptr;
            const auto text = text_of(arguments[2]);
            std::uint64_t expected{};
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), expected);
            if (!state || !state->desire_request || state->kind != Block::Kind::galactic_desire
                || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "invalid desire poll request"));
            if (auto applied = apply_desire_bonus(*state->desire_request, expected); !applied) return applied;
            continue;
        }
        if (operation == "galactic_budget_flush" && arguments.size() == 2 && player->galactic) {
            const auto category = data_.goal_categories.find(text_of(arguments[1]));
            auto* funding = dynamic_cast<GalacticFunding*>(player->galactic_funding.get());
            if (!funding || category == data_.goal_categories.end())
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request,
                    "Budget.Flush_Category requires its initialized funding owner and category"));
            const auto ledger = funding->ledger(player->player);
            if (!ledger)
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request,
                    "Budget.Flush_Category requires its initialized player ledger"));
            // WGA-24: registered categories without an account have no
            // available cash to clear. Do not create an account or fail.
            if (!ledger->categories.contains(category->second)) continue;
            if (auto flushed = funding->flush_category(player->player, category->second); !flushed) return flushed;
            continue;
        }
        if (operation == "galactic_retire_invasion" && arguments.size() == 2 && player->galactic) {
            const auto requested = handle_id(arguments[1], handle_block);
            auto block = requested ? blocks_.find(*requested) : blocks_.end();
            if (block != blocks_.end()) native_record_changed(native_all_players, 23, block->first);
            if (block == blocks_.end() || block->second.instance != plan->instance
                || block->second.kind != Block::Kind::galactic_invade || !block->second.galactic_request) continue;
            auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
            const auto* status = actions ? actions->invasion_status(block->second.galactic_request) : nullptr;
            // A refused invasion (absent from the world, not held by the lane) has nothing to release: a failed result.
            if (!status && actions && !actions->invasion_pending(block->second.galactic_request)) {
                block->second.finished = true; block->second.result = false; block->second.galactic_request = 0;
                continue;
            }
            if (!status || status->state != sim::galactic::GalacticSession::NativeInvasion::State::completed)
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "terminal invasion release requires its real completed result"));
            block->second.finished = true; block->second.result = status->success;
            if (auto retired = actions->retire_invasion(block->second.galactic_request); !retired) return retired;
            block->second.galactic_request = 0;
            continue;
        }
        if (operation == "galactic_poll" && arguments.size() == 2 && player->galactic) {
            const auto requested = handle_id(arguments[1], handle_block);
            auto block = requested ? blocks_.find(*requested) : blocks_.end();
            if (block != blocks_.end()) native_record_changed(native_all_players, 23, block->first);
            if (block == blocks_.end() || block->second.instance != plan->instance || !block->second.galactic_request) continue;
            auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
            if (!actions) return core::Result<void>::failure(detail::make_error(authoritative::codes::missing_api, "galactic poll requires native movement owner"));
            const auto force = taskforces_.find(block->second.taskforce);
            auto state = actions->poll_movement(block->second.galactic_request, force != taskforces_.end() && !force->second.units.empty());
            if (!state) return core::Result<void>::failure(state.error());
            block->second.finished = state.value().finished; block->second.galactic_actor = state.value().actor;
            continue;
        }
        native_records_changed(player->player, {4, 13, 14, 15, 16, 17, 32});
        native_record_changed(player->player, 22, plan->id);
        native_record_changed(player->player, 2, plan->goal);
        native_record_changed(player->player, 3, plan->goal);
        if (tf != taskforces_.end()) native_record_changed(native_all_players, 21, tf->first);
        native_record_changed(native_all_players, 23, id);
        native_records_changed(0, {27, 29, 30});
        if (operation == "galactic_desire" && arguments.size() == 6 && player->galactic) {
            const auto selected = handle_id(arguments[1], foc::handle_player);
            const auto target = handle_id(arguments[3], handle_ai_target);
            const auto bonus = number_of(arguments[4]), seconds = number_of(arguments[5]);
            if (!selected || *selected > std::numeric_limits<tactical::PlayerId>::max() || !target || !bonus || !seconds)
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "invalid desire search request"));
            auto request = make_desire_request(static_cast<tactical::PlayerId>(*selected), text_of(arguments[2]), *target, *bonus, *seconds);
            if (!request) return core::Result<void>::failure(request.error());
            Block block; block.id = id; block.instance = command.issuer; block.kind = Block::Kind::galactic_desire;
            block.desire_request = std::move(request).value();
            if (player->blocks.emplace(id, std::move(block)).second) index_runtime(runtime_index_.blocks, id, player->player);
            continue;
        }
        if (operation == "galactic_starbase" && arguments.size() == 3 && player->galactic) {
            const auto planet = handle_id(arguments[1], handle_game_object);
            const auto level = number_of(arguments[2]);
            if (!planet || !level || *level < real(0) || *level > real(5))
                return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "invalid starbase wait request"));
            Block block; block.id = id; block.instance = command.issuer; block.kind = Block::Kind::galactic_starbase;
            block.destination_object = *planet; block.side = truncate(*level);
            if (player->blocks.emplace(id, std::move(block)).second) index_runtime(runtime_index_.blocks, id, player->player);
            continue;
        }
        if ((operation == "galactic_move" || operation == "galactic_raid" || operation == "galactic_land" || operation == "galactic_launch" || operation == "galactic_form" || operation == "galactic_invade")
            && tf != taskforces_.end() && player->galactic) {
            auto* actions = dynamic_cast<galactic_ai::NativeActions*>(host_->galactic_execution.get());
            if (!actions) return core::Result<void>::failure(detail::make_error(authoritative::codes::missing_api, "galactic block requires native world owner"));
            galactic_ai::ActionRequest request;
            request.player = plan->player; request.plan = plan->id; request.taskforce = tf->second.id; request.block = id;
            request.object = tf->second.galactic_fleet; request.members = tf->second.units;
            request.kind = operation == "galactic_move" ? galactic_ai::ActionKind::move
                : operation == "galactic_raid" ? galactic_ai::ActionKind::raid
                : operation == "galactic_invade" ? galactic_ai::ActionKind::invade
                : operation == "galactic_land" ? galactic_ai::ActionKind::land
                : operation == "galactic_launch" ? galactic_ai::ActionKind::launch : galactic_ai::ActionKind::regroup;
            const bool movement = request.kind == galactic_ai::ActionKind::move || request.kind == galactic_ai::ActionKind::raid;
            if (movement) {
                const auto destination = arguments.size() == 3 ? handle_id(arguments[2], handle_game_object) : std::nullopt;
                const auto reach = galactic_movement_reach(plan->id);
                if (!destination || !reach) return core::Result<void>::failure(detail::make_error(authoritative::codes::invalid_request, "galactic move requires an object destination and retained goal reachability"));
                request.target = *destination; request.reach = *reach;
            } else if (!request.object || !actions->containing_fleet(plan->player, request.object)) {
                request.object = 0;
                for (const auto member : request.members) if (const auto fleet = actions->containing_fleet(plan->player, member)) { request.object = *fleet; break; }
            }
            auto admitted = actions->admit(request);
            if (!admitted) return core::Result<void>::failure(admitted.error());
            Block block; block.id = id; block.instance = command.issuer; block.taskforce = tf->second.id;
            block.kind = movement ? Block::Kind::move
                : request.kind == galactic_ai::ActionKind::invade ? Block::Kind::galactic_invade
                : request.kind == galactic_ai::ActionKind::land ? Block::Kind::galactic_land
                : request.kind == galactic_ai::ActionKind::launch ? Block::Kind::galactic_launch : Block::Kind::galactic_form;
            if (request.kind == galactic_ai::ActionKind::invade && admitted.value().admitted) {
                block.galactic_request = admitted.value().request; block.galactic_actor = request.object;
                block.finished = false; block.result = false;
            } else if (movement && admitted.value().admitted) {
                block.galactic_request = admitted.value().request;
                const auto& status = actions->movements().at(block.galactic_request);
                block.galactic_actor = status.actor; block.finished = status.finished;
            } else {
                block.finished = true; block.galactic_actor = admitted.value().admitted ? admitted.value().request : 0;
                if (request.kind == galactic_ai::ActionKind::invade) block.result = false;
                if (request.kind == galactic_ai::ActionKind::regroup || request.kind == galactic_ai::ActionKind::launch) {
                    tf->second.galactic_fleet = block.galactic_actor;
                    if (!tf->second.galactic_fleet) for (const auto member : tf->second.units)
                        if (const auto fleet = actions->containing_fleet(plan->player, member)) { tf->second.galactic_fleet = *fleet; break; }
                }
            }
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
            continue;
        }
        if (operation == "build_pad" && tf != taskforces_.end() && arguments.size() == 4) {
            const auto pad = handle_id(arguments[2], handle_game_object);
            const auto type = handle_id(arguments[3], handle_type);
            if (!pad || !type) continue;
            // WBP-48: any type the plan still holds on any pad it still holds, whichever TaskForces they were selected for.
            auto pairs = pad_pairs(*plan);
            if (!take_pad_pair(pairs, static_cast<tactical::TypeId>(*type), *pad)) continue;
            BuildTask task;
            task.taskforce = tf->second.id; task.block = id;
            task.type = static_cast<tactical::TypeId>(*type); task.producer = *pad; task.source = 2;
            task.direct_pad = true;
            player->tasks.push_back(task);
            Block block;
            block.kind = Block::Kind::produce; block.id = id;
            block.instance = command.issuer; block.taskforce = tf->second.id;
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
            // WBP-47/48: explicit Lua Build keeps its current-barrier timing and
            // uses the same reservation precheck as ordinary pad production.
            service_execution(*player, true);
        } else if (operation == "native_magic" && tf != taskforces_.end() && arguments.size() >= 3
            && host_->ai_world && host_->ai_world->goal_mode() == "GALACTIC") {
            const auto* actors = std::get_if<std::vector<Value>>(&arguments[2].data);
            if (!actors) continue;
            Block block; block.kind = Block::Kind::produce; block.id = id;
            block.instance = command.issuer; block.taskforce = tf->second.id;
            const auto requested_stage = arguments.size() > 3 ? handle_id(arguments[3], handle_game_object).value_or(0) : 0;
            const auto* synchronized = arguments.size() > 4 ? std::get_if<bool>(&arguments[4].data) : nullptr;
            if (!requested_stage) if (auto* goal = find_goal(*player, plan->goal); goal && goal->potential)
                goal->potential->target_contrast_disabled = true; // WGA-341, including direct creation
            const auto add_task = [&](std::uint64_t type, sim::EntityId object) {
                BuildTask task; task.taskforce = tf->second.id; task.block = id;
                task.type = static_cast<tactical::TypeId>(type); task.object = object;
                task.finished = task.allocated = task.joined = object != 0;
                task.state_entered = static_cast<std::uint64_t>(frame_);
                if (object) { task.staging = requested_stage; task.synchronized_staging = synchronized && *synchronized; }
                player->tasks.push_back(task);
            };
            const auto add_actor = [&](const Value& value, std::uint64_t type) {
                const auto object = handle_id(value, handle_game_object);
                if (!object) return;
                if (std::find(tf->second.units.begin(), tf->second.units.end(), *object) == tf->second.units.end())
                    tf->second.units.push_back(*object);
                player->assigned[*object] = tf->second.id;
                add_task(type, *object);
            };
            const auto first_task = player->tasks.size();
            const auto* creations = arguments.size() > 5 ? std::get_if<std::vector<Value>>(&arguments[5].data) : nullptr;
            if (creations) for (const auto& creation : *creations) {
                const auto* row = std::get_if<std::vector<Value>>(&creation.data);
                const auto type = row && !row->empty() ? handle_id((*row)[0], handle_type) : std::nullopt;
                if (!type) continue;
                if (row->size() == 1) add_task(*type, 0); // nothing was made, or a base, which hands back no object
                else for (std::size_t index = 1; index < row->size(); ++index) add_actor((*row)[index], *type);
            } else for (std::size_t index = 0; index < actors->size(); ++index) // a command saved without the rows
                add_actor((*actors)[index], index < tf->second.types.size() ? tf->second.types[index] : 0);
            // Repeated creation in the same script turn returns the same objects.
            // Only the first command consumes orders and reports failed types.
            const bool tell = !tf->second.sources.empty();
            for (auto index = first_task; index < player->tasks.size(); ++index) if (!player->tasks[index].finished) {
                player->tasks[index].finished = player->tasks[index].failed = true;
                if (tell && player->tasks[index].type) signal_production_failed(*player, player->tasks[index]);
            }
            mark_galactic_tasks_changed();
            tf->second.had_units |= !tf->second.units.empty();
            tf->second.sources.clear(); tf->second.producers.clear(); tf->second.pool_tokens.clear();
            // Immediate creation has no outstanding tasks, including an empty request.
            block.finished = block.result = true;
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
            record(plan, plan->player, "native_magic", tf->second.name);
        } else if ((operation == "produce" || operation == "build_all") && tf != taskforces_.end()) {
            if (player->galactic && (arguments.size() <= 2 || !handle_id(arguments[2], handle_game_object).value_or(0))) {
                if (auto* goal = find_goal(*player, plan->goal); goal && goal->potential)
                    goal->potential->target_contrast_disabled = true; // WGA-341
            }
            // EX-10: one build task per type the TaskForce still has to produce.
            Block block;
            block.kind = Block::Kind::produce;
            block.id = id;
            block.instance = command.issuer;
            block.taskforce = tf->second.id;
            // WBP-48: the pad builds come from the plan's pairs as they are now, in the order of the TaskForce's list. Entries of the
            // list that other orders have used up find no pair; a pair whose earlier order the pad refused has no entry any more.
            std::vector<PadPair> own;
            const bool pads = !player->galactic && host_->ai_world && host_->ai_world->available();
            if (pads) for (const auto& pair : pad_pairs(*plan)) if (pair.of(tf->second)) own.push_back(pair);
            // WBP-48: only the pad orders build on a pad. Produce_Force fails for such a type and uses nothing up.
            const bool builds_pads = operation == "build_all";
            bool ordered = false, pad_ordered = false;
            const auto order_pad = [&](std::vector<PadPair>::iterator pair) {
                BuildTask task;
                task.taskforce = tf->second.id; task.block = id;
                task.type = pair->type; task.producer = pair->pad; task.source = 2;
                // The pad's checks come first: a refused order uses nothing up.
                if (!pad_takes_construction(plan->player, pair->pad) || !take_pad_claim(*plan, pair->type, pair->pad))
                    task.finished = task.failed = true;
                own.erase(pair);
                player->tasks.push_back(task);
                ordered = pad_ordered = true;
            };
            const auto orders = tf->second.pending_orders();
            for (std::size_t index = 0; index < orders; ++index) {
                if (tf->second.types[index] == 0) continue;
                if (pads && !builds_pads && index < tf->second.sources.size() && tf->second.sources[index] == 2
                    && host_->ai_world->economy().pads.child(tf->second.types[index]) != nullptr) {
                    // An entry that a pad order has used up already asks for nothing.
                    const auto pair = std::find_if(own.begin(), own.end(), [&](const PadPair& row) { return row.type == tf->second.types[index]; });
                    if (pair == own.end() && index < tf->second.producers.size() && host_->ai_world->pads().contains(tf->second.producers[index]))
                        continue;
                    BuildTask task;
                    task.taskforce = tf->second.id; task.block = id;
                    task.type = tf->second.types[index]; task.source = 2;
                    task.finished = task.failed = true;
                    if (pair != own.end()) { task.producer = pair->pad; own.erase(pair); pad_ordered = true; }
                    player->tasks.push_back(task);
                    ordered = true;
                    emit_call(*plan, tf->second, "Production_Failed", {Value{authoritative::Handle{handle_type, task.type}}});
                    continue;
                }
                if (pads && index < tf->second.producers.size() && index < tf->second.sources.size() && tf->second.sources[index] == 2
                    && host_->ai_world->pads().contains(tf->second.producers[index])) {
                    auto pair = std::find_if(own.begin(), own.end(), [&](const PadPair& row) {
                        return row.type == tf->second.types[index] && row.pad == tf->second.producers[index]; });
                    if (pair == own.end()) pair = std::find_if(own.begin(), own.end(), [&](const PadPair& row) {
                        return row.type == tf->second.types[index]; });
                    if (pair != own.end()) order_pad(pair);
                    continue;
                }
                ordered = true;
                BuildTask task;
                task.taskforce = tf->second.id;
                task.block = id;
                task.type = tf->second.types[index];
                task.source = index < tf->second.sources.size() ? tf->second.sources[index] : 0;
                task.producer = index < tf->second.producers.size() ? tf->second.producers[index] : 0;
                task.pool_token = index < tf->second.pool_tokens.size() ? tf->second.pool_tokens[index] : 0;
                if (player->galactic) {
                    task.state_entered = static_cast<std::uint64_t>(frame_);
                    if (arguments.size() > 2) task.staging = handle_id(arguments[2], handle_game_object).value_or(0);
                    if (arguments.size() > 3) if (const auto* sync = std::get_if<bool>(&arguments[3].data)) task.synchronized_staging = *sync;
                    register_galactic_request(*player, *plan, task);
                    // WGA-521: a request takes its place on the waiting list when it is made, also while it still looks for a ship. The
                    // planet queues pass it over until it buys.
                    if (!plans_[plan->definition].magic) {
                        for (const auto& earlier : player->tasks) task.request_order = std::max(task.request_order, earlier.request_order);
                        ++task.request_order;
                    }
                    mark_galactic_tasks_changed();
                } else if (task.source == 2) {
                    // Non-pad purchases have no joining object. Keep their types after the member slots.
                    tf->second.types.push_back(task.type);
                }
                player->tasks.push_back(task);
            }
            if (builds_pads) while (!own.empty()) order_pad(own.begin());
            if (!ordered) block.finished = block.result = true;
            if (!player->galactic) tf->second.types.erase(tf->second.types.begin(), tf->second.types.begin() + orders);
            if (!tf->second.mixed_roster()) tf->second.sources.clear();
            tf->second.producers.clear();
            tf->second.pool_tokens.clear();
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
            record(plan, plan->player, "produce", tf->second.name);
            // WBP-48: its pads start in the same barrier as a direct Build's, so a plan that ends here has started and paid them. The
            // units of a mixed list wait for the execution service.
            if (pad_ordered) service_execution(*player, true);
        } else if (operation == "reinforce" && tf != taskforces_.end() && arguments.size() == 3) {
            const auto position = detail::position_of(*host_, arguments[2]);
            if (!position) continue;
            Block block;
            block.kind = Block::Kind::reinforce;
            block.id = id;
            block.instance = command.issuer;
            block.taskforce = tf->second.id;
            block.destination = *position;
            block.finished = tf->second.pooled.empty();
            // SAE-11: repeat calls wait for the original operation and never issue purchases.
            for (const auto& [active_id, retained] : ordered_runtime(&PlayerAi::blocks)) {
                const auto& active = *retained;
                if (active.kind == Block::Kind::reinforce && active.taskforce == block.taskforce
                    && !active.finished && active.waiting_on == 0) {
                    block.waiting_on = active_id;
                    block.finished = true;
                    break;
                }
            }
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
        } else if (operation == "move" && tf != taskforces_.end() && arguments.size() >= 4) {
            // EX-30: a movement block over the TaskForce's movers.
            Block block;
            block.kind = Block::Kind::move;
            block.id = id;
            block.instance = command.issuer;
            block.taskforce = tf->second.id;
            const std::string kind = text_of(arguments[2]);
            block.order = kind == "attack" ? Block::Order::attack
                : kind == "attack_move"   ? Block::Order::attack_move
                : kind == "guard"         ? Block::Order::guard
                                          : Block::Order::move;
            block.attack = block.order == Block::Order::attack || block.order == Block::Order::attack_move;
            if (const auto object = handle_id(arguments[3], handle_game_object)) {
                block.destination_object = *object;
            } else if (const auto* list = std::get_if<std::vector<Value>>(&arguments[3].data); list != nullptr && list->size() == 3) {
                math::Fixed* axes[] = {&block.destination.x, &block.destination.y, &block.destination.z};
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    const auto value = number_of((*list)[axis]);
                    if (!value) continue;
                    if (auto converted = numeric::to_fixed(*value)) *axes[axis] = converted.value();
                }
            }
            order_block(block, tf->second, *plan);
            record(plan, plan->player, "order", tf->second.name + " " + kind +
                (block.destination_object != 0 ? " object " + std::to_string(block.destination_object) : std::string(" point"))
                + members_of(tf->second.units));
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
        } else if (operation == "ambush" && tf != taskforces_.end() && arguments.size() >= 6) {
            Block block;
            block.kind = Block::Kind::ambush;
            block.id = id;
            block.instance = command.issuer;
            block.taskforce = tf->second.id;
            if (const auto object = handle_id(arguments[2], handle_game_object)) block.destination_object = *object;
            block.side = truncate(number_of(arguments[3]).value_or(Real{}));
            block.distance = number_of(arguments[4]).value_or(Real{});
            block.tolerance = number_of(arguments[5]).value_or(Real{});
            order_ambush(block, tf->second, *plan, true);
            record(plan, plan->player, "order", tf->second.name + " ambush " + std::to_string(block.side) +
                (block.finished ? " (no point)" : "") + members_of(tf->second.units));
            if (player->blocks.emplace(id, std::move(block)).second)
                index_runtime(runtime_index_.blocks, id, player->player);
        } else if (operation == "result" && arguments.size() >= 2) {
            if (const auto* flag = std::get_if<bool>(&arguments[1].data)) plan->result = *flag;
        } else if (operation == "purge") {
            plan->purge = true;
        } else if (operation == "removable" && arguments.size() >= 2) {
            if (const auto* flag = std::get_if<bool>(&arguments[1].data)) plan->removable = *flag;
        } else if (operation == "test_contrast" && arguments.size() >= 2) {
            // PL-46: the potential plan keeps whether its contrast is tested; no goal or no potential plan leaves nothing to set.
            if (const auto* flag = std::get_if<bool>(&arguments[1].data))
                if (auto* goal = find_goal(*player, plan->goal); goal && goal->potential) goal->potential->target_contrast_disabled = !*flag;
        } else if (operation == "add_force" && tf != taskforces_.end() && (arguments.size() == 5 || arguments.size() == 6)) {
            // #11911: only the list grows. The object's reservation, its free store place and its other TaskForce stay as they are.
            const auto object = handle_id(arguments[2], handle_game_object), fleet = handle_id(arguments[3], handle_game_object);
            const auto* is_fleet = std::get_if<bool>(&arguments[4].data);
            if (object && is_fleet) {
                AddedObjectMark mark{*is_fleet, std::nullopt};
                if (const auto* seen = host_->view->find(*object)) mark.owner = seen->owner;
                else if (arguments.size() == 6) mark.owner = handle_id(arguments[5], handle_player);
                add_to_force(tf->second, *object, fleet.value_or(0), mark);
            }
        } else if (operation == "release" && tf != taskforces_.end() && arguments.size() >= 3) {
            if (const auto handle = handle_id(arguments[2], handle_game_object)) {
                // EX-62: a unit the script knows by its creation reference is released as the unit itself.
                const ViewUnit* named = host_->view != nullptr ? host_->view->find(*handle) : nullptr;
                const sim::EntityId unit = named != nullptr ? named->id : *handle;
                const bool member = std::find(tf->second.units.begin(), tf->second.units.end(), unit) != tf->second.units.end();
                const bool assembling = member && player->assembling(tf->second.id);
                remove_member(tf->second, unit);
                player->assigned.erase(unit);
                if (member) {
                    release_claim(*player, plan->goal, unit);
                    const bool notify = nothing_left(tf->second);
                    if (assembling && tf->second.units.empty()) end_galactic_assembly(*player, tf->second, 0);
                    if (notify) signal_no_units(tf->second);
                }
            }
        } else if (operation == "release_all" && tf != taskforces_.end()) {
            // EX-14: releasing the whole of a TaskForce that has units signals it, units still being produced or not.
            const bool had_members = !tf->second.units.empty();
            if (had_members && player->assembling(tf->second.id)) {
                end_galactic_assembly(*player, tf->second, 0);
                signal_no_units(tf->second);
                continue;
            }
            if (player->galactic) {
                std::set<sim::EntityId> removed;
                for (const auto unit : tf->second.units)
                    if (removed.insert(unit).second) tf->second.remove_galactic_type(player->tasks, unit);
            }
            fail_galactic_assembly_members(tf->second, std::nullopt);
            for (const sim::EntityId unit : tf->second.units) {
                return_galactic_actor(tf->second, unit);
                player->assigned.erase(unit);
                release_claim(*player, plan->goal, unit);
            }
            if (!player->galactic) {
                auto& force = tf->second;
                while (!force.units.empty()) {
                    force.erase_tactical_member(force.units.size() - 1);
                    force.units.pop_back();
                }
            }
            tf->second.units.clear();
            if (player->galactic) tf->second.last_target.clear(); // the marks of Add_Force go with the list
            if (had_members) signal_no_units(tf->second);
        } else if (operation == "collect" && !player->galactic && tf != taskforces_.end()) {
            if (arguments.size() != 3) continue;
            const auto category = text_of(arguments[2]);
            std::uint64_t mask{};
            const auto parsed = std::from_chars(category.data(), category.data() + category.size(), mask);
            if (parsed.ec != std::errc{} || parsed.ptr != category.data() + category.size()) continue;
            // EX-12 / PL-13: only free objects matching the supplied category mask join.
            for (const ViewUnit& unit : host_->view->units) {
                if (!in_freestore(unit, plan->player)) continue;
                if (player->reserved.contains(unit.id) && player->reserved.at(unit.id) != plan->goal) continue;
                const auto* type = host_->type(unit.type);
                if (type == nullptr || (type->category_bits & mask) == 0) continue;
                tf->second.join_tactical(unit.id, unit.type);
                tf->second.had_units = true;
                player->assigned[unit.id] = tf->second.id;
            }
        } else if (operation == "attack_positioning" && tf != taskforces_.end() && arguments.size() >= 3) {
            // WTA-23: the flag of the TaskForce's current members. Switched on, a unit's first
            // positioning is at the next service (project choice), then every 150 frames. A space TaskForce's
            // call changes nothing: its plan decides where its units go.
            const auto* on = std::get_if<bool>(&arguments[2].data);
            if (on == nullptr || (host_->ai_world && host_->ai_world->goal_mode() == "SPACE")) continue;
            for (const sim::EntityId unit : tf->second.units) {
                if (!*on) {
                    for (auto& owner : players_) owner.positioning.erase(unit);
                    continue;
                }
                const auto* retained = positioning(unit);
                const bool added = retained == nullptr;
                auto state = retained ? *retained : AttackPositioning{};
                auto* owner = positioning_owner(unit);
                if (!owner) continue;
                for (auto& shard : players_) shard.positioning.erase(unit);
                state.instance = command.issuer;
                if (added) state.next = frame_ + 1;
                owner->positioning.emplace(unit, state);
            }
            record(plan, plan->player, "attack_positioning", tf->second.name + (*on ? " on" : " off") + members_of(tf->second.units));
        } else if (operation == "targeting_priorities" && tf != taskforces_.end() && arguments.size() == 5) {
            // WTA-21: every member whose type matches the filter (a squadron is judged by its first craft's type) takes the set
            // as an override; the sim gives it to each craft of a squadron member too. No filter matches every member.
            const auto set = number_of(arguments[2]);
            const std::string kind = text_of(arguments[3]);
            const std::string filter = text_of(arguments[4]);
            if (!set) continue;
            std::uint64_t mask{};
            if (kind == "mask") {
                const auto parsed = std::from_chars(filter.data(), filter.data() + filter.size(), mask);
                if (parsed.ec != std::errc{} || parsed.ptr != filter.data() + filter.size()) continue;
            }
            std::size_t applied = 0;
            for (const sim::EntityId id : tf->second.units) {
                const ViewUnit* unit = host_->view->find(id);
                if (unit == nullptr) continue;
                const AiType* type = host_->type(unit->type);
                if (type != nullptr && type->squadron) {
                    if (const AiType* craft = host_->type(type->squadron_unit)) type = craft;
                }
                if (kind == "mask" && (type == nullptr || (type->category_bits & mask) == 0)) continue;
                if (kind == "type" && (type == nullptr || type->name != filter)) continue;
                issue_targeting_set(*plan, *unit, static_cast<std::uint32_t>(truncate(*set)));
                ++applied;
            }
            record(plan, plan->player, "targeting_priorities", tf->second.name + " set " + std::to_string(truncate(*set))
                + (kind == "none" ? std::string{} : " filter " + filter) + " members " + std::to_string(applied));
        } else if (operation == "ability_refused" && tf != taskforces_.end() && arguments.size() == 3) {
            // WAB-34: a member whose switch failed reports the ability finished at once.
            const auto unit = handle_id(arguments[2], handle_game_object);
            if (unit && std::find(tf->second.units.begin(), tf->second.units.end(), *unit) != tf->second.units.end())
                emit_ability_finished(*plan, tf->second, *unit);
        } else if (operation == "block_proposal") {
            ++player->proposal_blocks;
            ++player->proposal_blockers[plan->goal];
        } else if (operation == "unblock_proposal") {
            const auto blocker = player->proposal_blockers.find(plan->goal);
            if (blocker != player->proposal_blockers.end()) {
                player->proposal_blocks -= blocker->second;
                player->proposal_blockers.erase(blocker);
            }
        }
    }
    if (!orders_.empty()) native_records_changed(0, {30});
    std::vector<authoritative::ScriptCommand> ordered;
    ordered.reserve(orders_.size() + kept.size());
    for (authoritative::ScriptCommand& order : orders_) {
        order.tick = report.tick;
        ordered.push_back(std::move(order));
    }
    orders_.clear();
    perception_executor_ = nullptr;
    for (auto& command : kept) ordered.push_back(std::move(command));
    report.commands = std::move(ordered);
    clear_native_fault_context();
    return core::Result<void>::success();
}

} // namespace eawr::script::foc::ai
