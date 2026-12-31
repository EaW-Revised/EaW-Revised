#include "session_tick.hpp"
#include "session_components.hpp"
#include "session_land_combat_internal.hpp" // include-guard: keep
#include "session_services.hpp"
#include "staging.hpp"
#include "tactical_internal.hpp"
#include "eawr/core/tick_profile.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <span>

namespace eawr::sim::tactical::session_detail {
// LE-BONUS / WPR-51: the land combat pass has already resolved this frame's hits.
// Publish completed research before the landing pass so even a same-frame unload
// reads the new profile. The shared checkpoint stores the committed profiles and
// each unit's applied bonuses, including the hidden occupants of a garrison.
core::Result<void> Tick::land_upgrade_bonuses() {
    if (impl_->bonus_categories.empty()) return core::Result<void>::success();
    const auto& accounts = *staging_->ledgers;
    auto& live = *surviving_->survivors;
    const bool changed = !std::equal(accounts.begin(), accounts.end(), impl_->ledgers.begin(), impl_->ledgers.end(),
        [](const PlayerEconomy& after, const PlayerEconomy& before) {
            return after.player == before.player && std::equal(after.completed.begin(), after.completed.end(),
                before.completed.begin(), before.completed.end(), [](const CompletedBuild& a, const CompletedBuild& b) {
                    return a.object == b.object && a.type == b.type && a.station == b.station;
                });
        });
    if (!changed && *staging_->next_id == impl_->next_id) return core::Result<void>::success();
    core::tick_profile::Scope phase("land-upgrade-bonuses");
    // New pad children and console companies need only their own lookup for unchanged sources.
    if (!changed) {
        auto child = std::lower_bound(live.begin(), live.end(), impl_->next_id,
            [](const LiveUnit& unit, EntityId id) { return unit.state.entity_id < id; });
        for (; child != live.end(); ++child) {
            const auto result = impl_->apply_bonuses(*child, impl_->bonuses_for(*child, true), Impl::BonusAdjustment::gain);
            if (!result) return result;
        }
        return core::Result<void>::success();
    }

    std::map<EntityId, TypeId> containers;
    for (const auto& account : accounts) for (const auto& held : account.completed)
        if (const auto* host = survivor(held.station)) containers.emplace(held.station, host->state.type_id);
    // WHE-18/19: clamp to retained maxima on loss, then add the signed gain.
    // Both reductions run once per owner/type, independent of the number of copies.
    std::vector<CombatBonuses> retained(impl_->ownership_keys.size());
    const auto profiles = executor.execute_phase("land-upgrade-profiles", tick_partition_count, [&](std::size_t partition) {
        const auto range = partition_range(partition, retained.size());
        const auto count = impl_->bonus_categories.size();
        const auto categories = std::span(impl_->bonus_parts).subspan(partition * count, count);
        for (auto slot = range.begin; slot < range.end; ++slot) {
            const auto key = impl_->ownership_keys[slot];
            retained[slot] = impl_->profile_bonuses(key, accounts, containers, categories, true, true);
            impl_->bonus_profiles[slot] = impl_->profile_bonuses(key, accounts, containers, categories);
        }
    });
    if (!profiles) return profiles;
    const auto update = [&](LiveUnit& unit) -> core::Result<void> {
        const auto slot = impl_->ownership_slot(unit.state.owner, unit.state.type_id);
        if (slot == retained.size()) return core::Result<void>::success();
        if (unit.state.entity_id < impl_->next_id) {
            const auto loss = impl_->apply_bonuses(unit, retained[slot], Impl::BonusAdjustment::loss);
            if (!loss) return loss;
        }
        return impl_->apply_bonuses(unit, impl_->bonus_profiles[slot], Impl::BonusAdjustment::gain);
    };
    std::array<std::optional<core::Diagnostic>, tick_partition_count> errors{};
    const auto applied = executor.execute_phase("land-upgrade-bonuses", tick_partition_count, [&](std::size_t partition) {
        const auto range = partition_range(partition, live.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto result = update(live[i]);
            if (!result) { errors[partition] = result.error(); break; }
        }
    });
    if (!applied) return applied;
    for (const auto& error : errors) if (error) return core::Result<void>::failure(*error);
    for (auto& entry : impl_->land->garrison_entries) for (auto& occupant : entry.second.hidden)
        if (auto result = update(occupant); !result) return result;
    // Capture already ran this frame. Publish the new player totals for the next
    // service, including when the last holder was lost or reassigned.
    if (!impl_->setup.campaign && impl_->tracks_player_effects()) {
        auto ledger = impl_->update_command_ledger(live, *staging_->next_id, executor, &accounts);
        if (!ledger) return core::Result<void>::failure(ledger.error());
        impl_->command_ledger = std::move(ledger).value();
    }
    impl_->committed_bonus_profiles.swap(impl_->bonus_profiles);
    return core::Result<void>::success();
}

// LC-54..57: the land step runs the shared tactical economy and pad services. Land fills the Tick stage
// optionals the space step opens in open_staging (the seam both steps share), so pad_lifecycle() and economy()
// are the very same functions; the command routes call the same execute_economy as space.
// Inert on land, each with a named TODO row in docs/behaviour/walks/land-combat.md:
//   LE-RESPAWN   a respawn batch scheduled by a destroy-when-child-dies pad is never serviced; a land death schedules none;
//   LE-LEVELUP   station level-up upgrades (the space-only station_upgrades phase);
//   LE-OCCUPY    a built child gets no occupancy of its own (the pad's collision stays);
//   LE-ORDER     the economy commands run after the frame's combat.
core::Result<void> Tick::land_economy(std::vector<LiveUnit>& live, const std::vector<PlayerCommand>& economy_commands,
    std::vector<EntityId>& unloaded, std::vector<Event>& events, std::vector<core::Diagnostic>& diagnostics) {
    // PU-06: the frame's combat losses are judged before anything is built, sold or captured, and before the income.
    judge_lost_structures(live);
    // Nothing to service: no command, no pad or construction, no income source and every account idle. This is the
    // frame of a land battle that never touches the economy, and it costs a few comparisons.
    // LC-52: a capture point needs the service only on the four-frame capture cadence; a build pad is visited every frame.
    bool pad_work = false;
    if (!impl_->pads.empty()) {
        if ((tick + 1) % 4 == 0) pad_work = true;
        else for (const auto& [id, state] : impl_->pads) {
            const auto unit = std::lower_bound(live.begin(), live.end(), id,
                [](const LiveUnit& row, const EntityId key) { return row.state.entity_id < key; });
            const auto* profile = unit != live.end() && unit->state.entity_id == id
                ? impl_->economy.pads.point(unit->state.type_id) : nullptr;
            if (profile == nullptr || profile->build_pad || state.under_construction != invalid_entity_id
                || state.constructed != invalid_entity_id) { pad_work = true; break; }
        }
    }
    // A standalone spawn must not wake the ordinary ledger sweep (which prunes off-roster shares).
    const bool service = pad_work || !impl_->construction.empty() || !impl_->earners.empty()
        || std::any_of(economy_commands.begin(), economy_commands.end(), [](const PlayerCommand& command) {
            return !std::holds_alternative<ScriptCreateObjectPayload>(command.payload);
        })
        || std::any_of(impl_->ledgers.begin(), impl_->ledgers.end(), [&](const PlayerEconomy& account) {
            // Stable combat, passive block, capture, weatherproof and tech sources need no service or ledger copy.
            for (const auto& held : account.completed) {
                const auto* upgrade = impl_->economy.upgrade(held.type);
                const auto* holder = live_unit(live, held.station);
                if (!upgrade || (upgrade->bonuses.empty() && upgrade->ability_enables.empty()
                    && !upgrade->increments_tech && !upgrade->weatherproof && !impl_->economy.capture_upgrade(held.type))
                    || !upgrade->income_modifiers.empty()
                    || impl_->economy.earner_stream(held.type) || !holder
                    || (!impl_->setup.campaign && !impl_->allied(account.player, holder->state.owner))) return true;
            }
            return !account.income_residuals.empty()
                || std::any_of(account.queues.begin(), account.queues.end(), [](const auto& queue) { return !queue.empty(); });
        });
    if (!service && economy_commands.empty()) return core::Result<void>::success();
    core::tick_profile::Scope profile("serial.tactical.land-economy");
    auto& land = *impl_->land;
    const auto first_new = impl_->next_id;
    const auto live_before = live.size();
    if (!gather_) gather_.emplace();
    if (!gather_->tick_work) gather_->tick_work.emplace();
    if (!gather_->reinforcement_work) gather_->reinforcement_work.emplace();
    if (!staging_) staging_.emplace();
    auto& staging = *staging_;
    if (!staging.arrivals) staging.arrivals.emplace(impl_->arrivals);
    if (!staging.unloaded) staging.unloaded.emplace();
    if (!staging.ledgers) staging.ledgers.emplace(impl_->ledgers);
    if (!staging.crafts) staging.crafts.emplace(impl_->crafts);
    if (!staging.respawns) staging.respawns.emplace(impl_->respawns);
    if (!staging.pad_requests) staging.pad_requests.emplace();
    if (!staging.shares) staging.shares.emplace(impl_->shares);
    if (!staging.arrived_squadrons) staging.arrived_squadrons.emplace();
    if (!staging.earners) staging.earners.emplace(impl_->earners);
    staging.next_id.emplace(impl_->next_id);
    if (!craft_prep_) craft_prep_.emplace();
    if (!craft_prep_->minds) craft_prep_->minds.emplace(impl_->minds);
    if (!tracked_) tracked_.emplace();
    if (!tracked_->production_census_visits) tracked_->production_census_visits.emplace(0);
    if (!impacts_) impacts_.emplace();
    impacts_->events.emplace(std::move(events));
    impacts_->killed.emplace(); // a respawn is never scheduled from a land death (LE-RESPAWN)
    if (!systems_) systems_.emplace();
    systems_->instances.emplace(); // pad_lifecycle writes instance scratch; the land publication rebuilds instances
    if (!surviving_) surviving_.emplace();
    surviving_->survivors.emplace(std::move(live));
    auto& survivors = *surviving_->survivors;
    auto& ledgers = *staging.ledgers;
    auto& arrivals = *staging.arrivals;
    auto& shares = *staging.shares;
    auto& earners = *staging.earners;
    auto& next_id = *staging.next_id;
    auto& crafts = *staging.crafts;
    auto& minds = *craft_prep_->minds;
    auto& pad_requests = *staging.pad_requests;
    auto& arrived_squadrons = *staging.arrived_squadrons;
    auto& placement_work = *gather_->reinforcement_work;
    auto& out_events = *impacts_->events;
    impl_->pad_stage.begin(impl_->pads, impl_->pads.size());
    impl_->construction_stage.begin(impl_->construction, impl_->construction.size() + impl_->pads.size());
    const auto restore_live = [&] {
        live = std::move(survivors);
        events = std::move(out_events);
    };

    // WBP-27/49: detach before this frame's growth, completion or sale.
    // Only the sparse linked sites are visited. The prior published identity
    // survives combat removal even for a newly landed or debug-created member.
    if (!land.content.builder_sellers.empty()) {
        auto& sites = impl_->pad_stage.values;
        for (auto it = sites.begin(); it != sites.end();) {
            const auto prior = impl_->handles.find(it->first);
            if (prior == impl_->handles.end() || !land.seller(impl_->registry.get<Identity>(prior->second).type_id)
                || live_unit(survivors, it->first)) {
                ++it;
                continue;
            }
            auto& timers = impl_->construction_stage.values;
            const auto timer = timers.find(it->second.under_construction);
            if (timer != timers.end() && timer->second.parent == it->first) {
                impl_->construction_stage.touch(timer->first);
                timer->second.parent = invalid_entity_id;
            }
            impl_->pad_stage.touch(it->first);
            land.ability_motion.erase(it->first);
            it = sites.erase(it);
        }
    }

    LandPadRemovals removals;
    if (!economy_commands.empty()) {
        core::tick_profile::Scope phase("land-economy-commands");
        // WPR-33: a buy with a prerequisite or a build limit reads the ownership census, which is recounted before the
        // frame's buys exactly as in space (the census is derived state and is not archived).
        const bool buying = std::any_of(economy_commands.begin(), economy_commands.end(), [&](const PlayerCommand& command) {
            if (std::holds_alternative<PadBuildPayload>(command.payload) && !land.content.builder_sellers.empty())
                return true;
            const auto* buy = std::get_if<BuyPayload>(&command.payload);
            if (buy == nullptr) return false;
            return std::any_of(impl_->economy.menus.begin(), impl_->economy.menus.end(), [&](const StationMenu& menu) {
                const auto* option = menu.find(buy->type);
                return option != nullptr && (option->requirements.current_player || option->requirements.current_allies
                    || !option->requirements.prerequisites.empty());
            });
        });
        if (buying) {
            const auto counted = impl_->count_owned(survivors, executor);
            if (!counted) { restore_live(); return core::Result<void>::failure(counted.error()); }
            *tracked_->production_census_visits += survivors.size();
        }
        UnitStage staged(std::move(survivors));
        bool ended_by_command = false;
        const auto route = [&](const PlayerCommand& ordered, const bool executing_pad) -> core::Result<void> {
            // WLAI-21..23: an AI reinforcement search is resolved here, against the ground and the account the landing is then
            // admitted in (units that moved or died this frame, companies landed by earlier commands of the frame). The recorded
            // command takes the chosen position; a search without one is no command, so the replay holds neither.
            PlayerCommand resolved;
            const PlayerCommand* active = &ordered;
            if (std::holds_alternative<ReinforcePayload>(ordered.payload) && impl_->reinforcement_searches.contains(ordered.key)) {
                resolved = ordered;
                const auto offered = impl_->resolve_land_reinforcement_search(
                    ordered.key, std::get<ReinforcePayload>(resolved.payload), staged, ledgers, shares);
                if (!offered) return core::Result<void>::failure(offered.error());
                const auto recorded = std::find_if(impl_->executed.rbegin(), impl_->executed.rend(),
                    [&](const PlayerCommand& entry) { return entry.key == ordered.key; });
                if (recorded != impl_->executed.rend()) {
                    if (offered.value()) *recorded = resolved;
                    else impl_->executed.erase(std::next(recorded).base());
                }
                if (!offered.value()) return core::Result<void>::success();
                active = &resolved;
            }
            const PlayerCommand& command = *active;
            Impl::EconomyStage stage{ledgers, arrivals, shares, crafts, minds, arrived_squadrons,
                staging.born_spawners, earners, next_id, impl_->pad_stage.values, impl_->construction_stage.values,
                pad_requests, impl_->pad_stage, impl_->construction_stage, pending_economy_cues_, &placement_work};
            const auto first_added = next_id;
            std::optional<UnitState> sold_before;
            bool linked_child = false;
            if (std::holds_alternative<PadSellPayload>(command.payload) && !command.units.empty()) {
                const auto sold = staged.find(command.units.front());
                if (sold != staged.end()) {
                    sold_before = sold->second.state;
                    // WBP-32 clears the completed link before erasing the child. Read the current
                    // staged links here, including changes by earlier commands this tick.
                    if (!land.garrison_entries.empty())
                        linked_child = std::any_of(stage.pads.begin(), stage.pads.end(),
                            [&](const auto& pad) { return pad.second.constructed == sold_before->entity_id; });
                }
            }
            const auto before_events = out_events.size();
            // Skirmish extension of RCC-006. Like space, replace a running countdown without removing units.
            // Keep the result staged until land_commit_victory. LR-OUTCOME will finalize any deployed members
            // and stop the remaining groups. Later calls this tick must not take another company from the pool.
            const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload);
            if (cheat && cheat->kind == BattleCheatKind::end_battle) {
                const bool ended = pending_outcome_ && pending_outcome_->end_tick <= tick;
                if (!ended) {
                    const auto winner = static_cast<PlayerId>(cheat->value);
                    const auto condition = impl_->victory.condition != VictoryCondition::none
                        ? impl_->victory.condition : VictoryCondition::all_enemy_units_destroyed;
                    pending_outcome_ = BattleOutcome{condition, winner, current_team(winner), tick, invalid_entity_id, tick};
                    pending_victory_event_ = Event{tick, EventKind::victory, winner};
                    ended_by_command = true;
                }
                out_events.push_back(Event{tick, ended ? EventKind::order_rejected : EventKind::order_accepted,
                    command.key.player_id, command.key.sequence, invalid_entity_id, OrderKind::battle_cheat,
                    ended ? RejectReason::battle_decided : RejectReason::none});
            } else if (ended_by_command && std::holds_alternative<ReinforcePayload>(command.payload)) {
                out_events.push_back(Event{tick, EventKind::order_rejected, command.key.player_id, command.key.sequence,
                    invalid_entity_id, OrderKind::reinforce, RejectReason::battle_decided});
            } else if (std::holds_alternative<ScriptCreateObjectPayload>(command.payload)) {
                Event event{tick, EventKind::order_accepted, command.key.player_id, command.key.sequence,
                    invalid_entity_id, OrderKind::script_create_object};
                event.reason = impl_->outcome || pending_outcome_ ? RejectReason::battle_decided
                    : impl_->execute_land_spawn(command, staged, stage, event);
                if (event.reason != RejectReason::none) event.kind = EventKind::order_rejected;
                out_events.push_back(event);
            } else if (auto executed = impl_->execute_economy(command, tick, staged, stage, out_events, nullptr, executing_pad); !executed)
                return executed;
            if (first_added != next_id && first_added != invalid_entity_id) {
                for (auto id = first_added; id < next_id; ++id) {
                    const auto added = staged.find(id);
                    if (added != staged.end()) track_victory_change(nullptr, &added->second.state, false);
                }
            }
            if (sold_before && out_events.size() > before_events && out_events.back().kind == EventKind::order_accepted
                && std::holds_alternative<PadSellPayload>(command.payload)) {
                track_victory_change(&*sold_before, nullptr, true);
                if (linked_child) removals.sold_children.insert(sold_before->entity_id);
            }
            if (out_events.size() > before_events && out_events.back().kind == EventKind::order_rejected) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    (command.debug ? land_console_refusal_prefix(command.key.player_id) : std::string{})
                        + command_context(command.key) + ": " + std::string(to_string(out_events.back().order)) + " rejected ("
                        + std::string(to_string(out_events.back().reason)) + ")", {}, core::Severity::warning));
            }
            return core::Result<void>::success();
        };
        core::Result<void> failure = core::Result<void>::success();
        for (const auto& command : economy_commands) {
            if (auto done = route(command, false); !done) { failure = done; break; }
        }
        // WBP-10: the delayed human pad requests execute after the frame's commands, in request order.
        if (failure) for (std::size_t index = 0; index < pad_requests.size(); ++index) {
            const auto request = pad_requests[index];
            if (auto done = route(request, true); !done) { failure = done; break; }
        }
        survivors = staged.release();
        if (!failure) { restore_live(); return failure; }
    }

    // #13444: the standing form of the console's `complete`, after the frame's own orders.
    for (const auto player : instant_build_)
        impl_->complete_builds(player, tick, [&survivors](const EntityId id) { return live_unit(survivors, id); }, ledgers);

    // WBP-16: an under-construction object heals by its increment on every frame after its creation frame, so the
    // completed child inherits the built fraction of its hull. Space does this inside the per-unit systems service;
    // land has no such pass and the construction set is sparse (a few pads), so it is stepped here, before completion.
    for (const auto& [id, building] : impl_->construction_stage.values) {
        if (building.parent == invalid_entity_id) continue;
        auto* unit = live_unit(survivors, id);
        if (unit == nullptr || !unit->durability || tick <= building.start_frame || unit->durability->hull.raw() <= 0) continue;
        const auto* health = impl_->health_profile(*unit);
        if (health == nullptr) continue;
        unit->durability->hull = service_construction(unit->durability->hull, health->max_hull, building);
    }
    // LC-52/53: capture runs before the pad lifecycle, as the space systems pass does.
    if (!impl_->pad_stage.values.empty()) {
        core::tick_profile::Scope phase("land-capture");
        if (auto done = land_capture(survivors, out_events); !done) { restore_live(); return done; }
    }
    if (!impl_->pads.empty() || !impl_->construction.empty()) {
        core::tick_profile::Scope phase("land-pad-lifecycle");
        if (auto done = pad_lifecycle(); !done) { restore_live(); return done; }
        judge_lost_structures(survivors); // PU-06: a killed pad killed its child too
    }
    if (!ledgers.empty() || !earners.empty()) {
        core::tick_profile::Scope phase("land-economy-service");
        if (service) {
            if (auto done = economy(); !done) { restore_live(); return done; }
        }
        // A spawn-only tick skips the ledger sweep but still inherits the held profiles.
        // On a completion tick, publish only after holder pruning and queue completion.
        if (auto done = land_upgrade_bonuses(); !done) { restore_live(); return done; }
    }

    // Registration of the creations and removals this frame made. Only a frame that touched a pad, a
    // construction or a command can have created or removed an object; the sweep is skipped otherwise.
    const bool changed = !economy_commands.empty() || !impl_->pad_stage.dirty.empty() || !impl_->construction_stage.dirty.empty()
        || survivors.size() != live_before || next_id != first_new;
    impl_->pad_stage.commit(impl_->pads);
    impl_->construction_stage.commit(impl_->construction);
    impl_->ledgers = std::move(ledgers);
    impl_->arrivals = std::move(arrivals);
    impl_->shares = std::move(shares);
    impl_->earners = std::move(earners);
    impl_->next_id = next_id;
    staging.respawns->commit();
    staging.crafts->commit();
    craft_prep_->minds->commit();
    if (!pending_productions_.empty()) {
        auto productions = *impl_->productions;
        productions.insert(productions.end(), pending_productions_.begin(), pending_productions_.end());
        impl_->productions = std::make_shared<const std::vector<BattleProduction>>(std::move(productions));
        pending_productions_.clear();
    }
    if (!pending_economy_cues_.empty()) {
        auto cues = *impl_->economy_cues;
        cues.insert(cues.end(), pending_economy_cues_.begin(), pending_economy_cues_.end());
        impl_->economy_cues = std::make_shared<const std::vector<BattleEconomyCue>>(std::move(cues));
        pending_economy_cues_.clear();
    }
    if (changed) {
        const auto present = [&](const EntityId id) {
            const auto found = std::lower_bound(survivors.begin(), survivors.end(), id,
                [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
            return found != survivors.end() && found->state.entity_id == id;
        };
        auto& removed = removals.roots;
        for (const auto& [id, pose] : land.static_roots) {
            static_cast<void>(pose);
            if (!present(id)) removed.push_back(id);
        }
        for (const auto id : removed) {
            // Parent loss can remove a completed child without a separate combat death.
            land.retire_production_exclusion(id, impl_->completed_tick);
            land.static_roots.erase(id);
            land.bindings.erase(id);
            std::erase(land.dynamic_children, id);
        }
        if (!removed.empty() && land_free_occupancy_at_death) {
            std::vector<LandOccupation> occupations;
            bool freed = false;
            for (const auto& occupation : land.occupancy.occupations()) {
                if (present(occupation.object)) occupations.push_back(occupation); else freed = true;
            }
            if (freed) if (auto committed = land.occupancy.commit(occupations, executor); !committed) {
                restore_live();
                return committed;
            }
        }
        if (!removed.empty() && !land.garrison_entries.empty()) {
            if (auto done = land_garrison_deaths(survivors, unloaded, {}, &removals); !done) { restore_live(); return done; }
        }
        // A creation joins the roster as a static root: the built child neither moves nor squads (LE-OCCUPY).
        const auto created = std::lower_bound(survivors.begin(), survivors.end(), first_new,
            [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
        for (auto unit = created; unit != survivors.end(); ++unit) {
            const auto id = unit->state.entity_id;
            if (land.static_roots.contains(id) || land.bindings.contains(id)) continue;
            land.bindings.emplace(id, std::pair{unit->state.type_id, unit->state.owner});
            land.static_roots.emplace(id, unit->state);
            land.dynamic_children.insert(std::upper_bound(land.dynamic_children.begin(), land.dynamic_children.end(), id), id);
        }
    }
    restore_live();
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical::session_detail
