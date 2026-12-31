#include "eawr/core/load_profile.hpp"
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
#include "session_land_internal.hpp"
#include "session_tick.hpp"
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

void session_detail::Tick::note_pool_return(const UnitState& unit, const bool garrison, const bool team_member) {
    // MAT-15: only in an attract session, only for an object that is neither a garrison unit nor a team
    // member, and only for a type the setup lists (Build_Tab_Space_Units). The company type of a
    // purchased team is its purchase identity.
    if (!impl_->setup.attract_pool || garrison || team_member) return;
    const auto& types = impl_->setup.attract_pool->types;
    const auto type = purchase_identity(unit);
    if (!std::binary_search(types.begin(), types.end(), type)) return;
    pool_returns_.push_back({unit.owner, type});
}

core::Result<void> session_detail::Tick::pad_lifecycle() {
    auto& tick_work = gather_.value().tick_work.value();
    auto& respawns = staging_.value().respawns.value();
    auto& earners = staging_.value().earners.value();
    auto& next_id = staging_.value().next_id.value();
    auto& events = impacts_.value().events.value();
    auto& killed = impacts_.value().killed.value();
    auto& instances = systems_.value().instances.value();
    auto& survivors = surviving_.value().survivors.value();
    auto& pads = impl_->pad_stage.values;
    auto& construction = impl_->construction_stage.values;
    // WBP-16/18/19: ordered lifecycle commit of the partitioned object services.
    // Damage has resolved first; lethal damage wins over a same-frame deadline (U-BP-1).
    const auto pad_survivor = [&](const EntityId id) -> LiveUnit* {
        const auto found = std::lower_bound(survivors.begin(), survivors.end(), id,
            [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
        return found != survivors.end() && found->state.entity_id == id ? &*found : nullptr;
    };
    std::vector<EntityId> replaced_children;
    std::optional<core::Diagnostic> transfer_error;
    // WBP-27/28: ordered child-death notification, distinct from bare detach.
    const auto child_died = [&](const EntityId parent_id, PadState& state) -> bool {
        auto* parent = pad_survivor(parent_id);
        if (parent == nullptr) return false;
        const auto* profile = impl_->economy.pads.point(parent->state.type_id);
        if (profile == nullptr && impl_->land && impl_->land->seller(parent->state.type_id)) {
            // Noncapturing carrier. A lost child cannot strip the member's owner.
            impl_->pad_stage.touch(parent_id);
            state = PadState{parent->state.owner};
            return false;
        }
        if (profile == nullptr) return false;
        impl_->pad_stage.touch(parent_id);
        state.under_construction = invalid_entity_id;
        state.constructed = invalid_entity_id;
        if (profile->destroy_when_child_dies) {
            killed.push_back(parent->state);
            // PU-06: the pad is only deleted after its child, so its end beats nobody.
            events.push_back(destruction_event(tick, EventKind::unit_destroyed, parent->state, 0, 0, false));
            replaced_children.push_back(parent_id);
        } else {
            // WBP-28: only a capture point goes neutral. Any other pad stays with its owner, who can build there again.
            if (profile->captures) {
                const auto before = parent->state;
                // WNO-23/42: surviving-pad reclamation is also a real ownership transfer.
                // This notification visits only the child-death event and held bonus objects.
                std::map<EntityId, TypeId> containers;
                for (const auto& account : staging_->ledgers.value()) for (const auto& held : account.completed) {
                    if (const auto* host = pad_survivor(held.station)) containers.emplace(held.station, host->state.type_id);
                }
                std::vector<CombatBonuses> categories(impl_->bonus_categories.size());
                const auto bonuses = impl_->command_bonuses_for(*parent, impl_->command_ledger,
                    staging_->ledgers.value(), containers, categories, nullptr, true, impl_->economy.pads.neutral);
                if (const auto changed = impl_->transfer_owner(*parent, impl_->economy.pads.neutral, bonuses); !changed) {
                    transfer_error = changed.error();
                    return false;
                }
                track_victory_change(&before, &parent->state, true);
                if (before.owner != parent->state.owner)
                    events.push_back(Event{tick, EventKind::pad_captured, parent->state.owner, before.owner, parent_id});
                state.target = impl_->economy.pads.neutral;
                state.progress = {};
            }
            state.cooldown_start = profile->rebuild_frames != 0 ? tick : 0;
            state.cooldown_until = profile->rebuild_frames != 0 ? tick + profile->rebuild_frames : 0;
            const auto instance = std::lower_bound(instances.begin(), instances.end(), parent_id,
                [](const TacticalInstance& entry, const EntityId id) { return entry.entity_id < id; });
            if (instance != instances.end() && instance->entity_id == parent_id)
                *instance = impl_->instance_for(*parent, instance->fixed_transform, tick + 1);
        }
        return profile->destroy_when_child_dies;
    };
    for (auto iterator = construction.begin(); iterator != construction.end();) {
        const auto id = iterator->first;
        const auto state = iterator->second;
        auto* child = pad_survivor(id);
        // An orphaned UC keeps its paid state and hull but never becomes due.
        if (child && impl_->land && state.parent == invalid_entity_id) { ++iterator; continue; }
        auto* parent = pad_survivor(state.parent);
        const auto pad = pads.find(state.parent);
        if (child == nullptr || parent == nullptr || pad == pads.end()) {
            // #7886: a script despawn detaches the child; it is not a death (no respawn, no station destruction or capture).
            if (child == nullptr && parent != nullptr && pad != pads.end() && !despawned_.contains(id)) child_died(state.parent, pad->second);
            impl_->construction_stage.touch(id);
            if (pad != pads.end()) impl_->pad_stage.touch(state.parent);
            if (pad != pads.end()) pad->second.under_construction = invalid_entity_id;
            if (child != nullptr) {
                if (!despawned_.contains(state.parent)) note_lost_structure(child->state); // PU-06: killing a pad kills its child
                replaced_children.push_back(id);
            }
            iterator = construction.erase(iterator);
            continue;
        }
        if (tick < state.finish_frame) { ++iterator; continue; }
        impl_->construction_stage.touch(id);
        impl_->pad_stage.touch(state.parent);
        const auto* profile = impl_->economy.pads.child(child->state.type_id);
        if (impl_->land) {
            if (const auto* seller = impl_->land->seller(parent->state.type_id)) {
                const auto* buyer = impl_->player_of(state.builder);
                const auto* offer = buyer ? seller->find(buyer->faction_id, child->state.type_id) : nullptr;
                profile = offer ? &offer->product : nullptr;
            }
        }
        const auto* final_health = profile != nullptr ? impl_->base_profile(state.builder, profile->constructed) : nullptr;
        if (profile != nullptr && final_health != nullptr && next_id != invalid_entity_id
            && pad->second.under_construction == id) {
            const auto final_id = next_id;
            auto position = child->state.position;
            // WBP-18: the completed child is raised 0.1 code units above the attachment.
            const auto raised = math::add(position.z, math::Fixed::from_raw(math::Fixed::scale / 10));
            if (!raised) return core::Result<void>::failure(raised.error());
            position.z = raised.value();
            auto final = impl_->new_unit(UnitState{final_id, profile->constructed, state.builder,
                position, parent->state.rotation, {}}, tick);
            if (auto assigned = impl_->attribute_output(final.state, child->state.controller_seat); !assigned) return assigned;
            const auto fraction = math::divide(child->durability->hull,
                impl_->base_profile(child->state.owner, child->state.type_id)->max_hull);
            if (!fraction) return core::Result<void>::failure(fraction.error());
            const auto hull = math::multiply(final_health->max_hull, fraction.value());
            if (!hull) return core::Result<void>::failure(hull.error());
            pad->second.constructed = final_id;
            events.push_back(Event{tick, EventKind::pad_construction_completed, state.builder, id, final_id});
            pending_productions_.push_back({state.builder, profile->constructed, tick});
            final.durability->hull = hull.value();
            const auto transform = unit_transform(final);
            if (!transform) return core::Result<void>::failure(transform.error());
            instances.push_back(impl_->instance_for(final, transform.value(), tick + 1));
            track_victory_change(nullptr, &final.state, false);
            survivors.push_back(std::move(final));
            next_id = final_id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : final_id + 1;
            // WBP-22/WPR-16: admission precedes this frame's income pass.
            if (impl_->economy.earner_stream(profile->constructed) != nullptr) earners.emplace_back(final_id, state.builder);
            const std::array<EntityId, 1> created{final_id};
            if (auto defaults = request_survivor_defaults(created); !defaults) return defaults;
        }
        pad->second.under_construction = invalid_entity_id;
        replaced_children.push_back(id);
        iterator = construction.erase(iterator);
    }
    // WBP-27: freeze a sorted prefix for prior UC replacements. Final-child deaths
    // append removals but return their parent result directly, preserving O(P log D)
    // membership work without searching a growing removal vector for every pad.
    std::sort(replaced_children.begin(), replaced_children.end());
    const auto prior_removals = replaced_children.size();
    const auto previously_removed = [&](const EntityId id) {
        ++tick_work.pad_death_membership_work;
        return std::binary_search(replaced_children.begin(), replaced_children.begin() + prior_removals, id,
            [&](const EntityId left, const EntityId right) {
                ++tick_work.pad_death_membership_work;
                return left < right;
            });
    };
    // Commit the matching parent links; removed parents never retain their old child.
    for (auto iterator = pads.begin(); iterator != pads.end();) {
        if (pad_survivor(iterator->first) == nullptr
            || previously_removed(iterator->first)) {
            impl_->pad_stage.touch(iterator->first);
            if (iterator->second.constructed != invalid_entity_id) {
                const auto* child = pad_survivor(iterator->second.constructed);
                if (child != nullptr && !despawned_.contains(iterator->first)) note_lost_structure(child->state); // PU-06
                replaced_children.push_back(iterator->second.constructed);
            }
            iterator = pads.erase(iterator);
        } else {
            if (iterator->second.constructed != invalid_entity_id && pad_survivor(iterator->second.constructed) == nullptr) {
                if (despawned_.contains(iterator->second.constructed)) {
                    impl_->pad_stage.touch(iterator->first);
                    iterator->second.constructed = invalid_entity_id;
                    ++iterator;
                    continue;
                }
                if (child_died(iterator->first, iterator->second)) {
                    iterator = pads.erase(iterator);
                    continue;
                }
            }
            // The mobile map is sparse: no empty static point, capture or
            // lingering site once a sale, loss or failed replacement unlinks it.
            if (impl_->land && !iterator->second.under_construction && !iterator->second.constructed
                && impl_->land->seller(pad_survivor(iterator->first)->state.type_id)) {
                impl_->pad_stage.touch(iterator->first);
                iterator = pads.erase(iterator);
            } else ++iterator;
        }
    }
    // WHZ-52/WBP-29/49: only actual deaths schedule; UC replacement and detach do not.
    // This serial queue visits death/creation events, never the whole live world.
    if (transfer_error) return core::Result<void>::failure(*transfer_error);
    for (const auto& dead : killed) {
        const auto replacement = respawn_after_death(dead, impl_->economy.pads);
        if (!replacement) continue;
        const auto due = tick + impl_->economy.pads.replacement(dead.type_id)->frames;
        respawns[due].objects.push_back(*replacement);
    }
    if (!replaced_children.empty()) {
        std::sort(replaced_children.begin(), replaced_children.end());
        std::erase_if(survivors, [&](const LiveUnit& unit) {
            const bool removed = std::binary_search(replaced_children.begin(), replaced_children.end(), unit.state.entity_id);
            // The sparse journal suppresses a duplicate notification for a dead parent.
            if (removed) track_victory_change(&unit.state, nullptr, false);
            return removed;
        });
        std::erase_if(instances, [&](const TacticalInstance& instance) {
            return std::binary_search(replaced_children.begin(), replaced_children.end(), instance.entity_id);
        });
    }

    mark("survivors", false);
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::station_upgrades() {
    if (impl_->setup.domain != BattleDomain::space) return core::Result<void>::success();
    auto& minds = craft_prep_.value().minds.value();
    auto& ledgers = staging_.value().ledgers.value();
    auto& earners = staging_.value().earners.value();
    auto& next_id = staging_.value().next_id.value();
    const auto& frame = tracked_.value().frame.value();
    auto& events = impacts_.value().events.value();
    auto& projectiles = impacts_.value().projectiles.value();
    auto& instances = systems_.value().instances.value();
    auto& survivors = surviving_.value().survivors.value();
    auto& spawners = fighters_.value().spawners.value();
    const auto& squadron_table = impl_->motion.squadrons;
    const auto increase_tech = [&](const PlayerId owner) {
        for (auto& account : ledgers) {
            if (!impl_->allied(owner, account.player)) continue;
            const auto maximum = impl_->economy.player(account.player)->max_tech;
            if (account.tech_level < maximum) ++account.tech_level;
        }
    };
    // WSL-31/WFO-31: service held objects before the late queues can create more.
    // The initial WSL-31 deadline is creation + an inclusive 0..2 draw. Traversal
    // has already ended at creation, so the first eligible service is 1 or 2 frames later.
    // WPR-52: ordered lifecycle commit over held upgrades, not a new live-world sweep.
    for (auto& account : ledgers) {
        for (std::size_t index = 0; index < account.completed.size();) {
            const auto held = account.completed[index];
            const auto* upgrade = impl_->economy.upgrade(held.type);
            if (upgrade == nullptr || !upgrade->level_up) { ++index; continue; }
            if (!held.level_up_service_frame || tick < *held.level_up_service_frame) { ++index; continue; }
            const auto* previous = survivor(held.station);
            if (previous == nullptr) { account.completed.erase(account.completed.begin() + static_cast<std::ptrdiff_t>(index)); continue; }
            const auto old = *previous;
            const auto* menu = impl_->economy.menu(old.state.type_id, impl_->player_of(old.state.owner)->faction_id);
            if (menu == nullptr || menu->next_level == 0
                || impl_->economy.disabled_types.contains(held.type)
                || impl_->economy.disabled_types.contains(menu->next_level)) {
                // WSL-31/32: the first eligible service attempts once, even without a next type.
                account.completed.erase(account.completed.begin() + static_cast<std::ptrdiff_t>(index));
                continue;
            }
            if (next_id == invalid_entity_id || next_id == std::numeric_limits<EntityId>::max()) {
                return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit, "station replacement ID space exhausted"));
            }
            // 1. New type, same owner, position and facing; it receives a fresh stable ID.
            const auto replacement_id = next_id++;
            auto replacement = impl_->new_unit(UnitState{replacement_id, menu->next_level, old.state.owner,
                old.state.position, old.state.rotation, {}}, tick);
            if (auto assigned = impl_->attribute_output(replacement.state, old.state.controller_seat); !assigned) return assigned;
            replacement.state.garrison_enabled = old.state.garrison_enabled; // FL-13: upgrades preserve the object flag
            replacement.garrison_unit = old.garrison_unit; // WU-37: replacement retains object provenance
            // 2. Carry hardpoints by list index; disabled/destroyed become disabled at 0.1.
            if (replacement.durability && old.durability) {
                carry_station_hardpoints(*impl_->health_profile(old), *old.durability,
                    *impl_->health_profile(replacement), *replacement.durability);
            }
            // WSW-48: transferred disabled state immediately updates the allied gate.
            publish_special_hardpoints(replacement);
            // WPR-53 (project): references follow the logical station; invalid slots fall back to hull.
            const auto* replacement_health = impl_->health_profile(replacement);
            const auto transfer = [&](EntityId& target, std::uint32_t& hardpoint) {
                if (target != held.station) return;
                target = replacement_id;
                if (hardpoint != no_hardpoint && (replacement_health == nullptr
                    || !damage_target_valid(*replacement_health, hardpoint))) hardpoint = no_hardpoint;
            };
            std::vector<SquadronState*> squadron_refs;
            for (const auto& [id, mind] : minds) {
                if (mind.target == held.station || mind.escorted == held.station) squadron_refs.push_back(&minds.at(id));
            }
            const auto transferred = executor.execute_phase("station-references", tick_partition_count,
                [&](const std::size_t partition) {
                    const auto units = partition_range(partition, survivors.size());
                    for (auto slot = units.begin; slot < units.end; ++slot) {
                        auto& unit = survivors[slot];
                        transfer(unit.state.order.target, unit.state.order.hardpoint);
                        if (unit.combat) {
                            transfer(unit.combat->attack_target, unit.combat->attack_hardpoint);
                            for (auto& weapon : unit.combat->weapons) {
                                if (weapon.opportunity.target == held.station) weapon.opportunity.target = replacement_id;
                            }
                        }
                        if (unit.abilities) for (auto& ability : unit.abilities->slots) transfer(ability.target, ability.target_hardpoint);
                    }
                    const auto squads = partition_range(partition, squadron_refs.size());
                    for (auto slot = squads.begin; slot < squads.end; ++slot) {
                        auto& mind = *squadron_refs[slot];
                        transfer(mind.target, mind.target_hardpoint);
                        if (mind.escorted == held.station) mind.escorted = replacement_id;
                    }
                    const auto shots = partition_range(partition, projectiles.size());
                    for (auto slot = shots.begin; slot < shots.end; ++slot) {
                        auto& shot = projectiles[slot];
                        transfer(shot.target, shot.target_hardpoint);
                        if (shot.shooter == held.station) shot.shooter = replacement_id;
                    }
                });
            if (!transferred) return core::Result<void>::failure(transferred.error());
            // 3/4. Move held objects and every allied queue entry, then raise allied tech.
            account.completed.erase(account.completed.begin() + static_cast<std::ptrdiff_t>(index));
            for (auto& ledger : ledgers) {
                for (auto& object : ledger.completed) if (object.station == held.station) object.station = replacement_id;
                if (impl_->allied(old.state.owner, ledger.player)) for (auto& queue : ledger.queues) {
                    for (auto& entry : queue) if (entry.station == held.station) entry.station = replacement_id;
                }
            }
            increase_tech(account.player);
            // 5. Removal without a destruction event: no kill, explosion or victory test.
            track_victory_change(&old.state, &replacement.state, false);
            std::erase_if(survivors, [&](const LiveUnit& unit) { return unit.state.entity_id == held.station; });
            std::erase_if(instances, [&](const TacticalInstance& unit) { return unit.entity_id == held.station; });
            survivors.push_back(std::move(replacement));
            instances.push_back(impl_->instance_for(survivors.back(),
                math::to_matrix(old.state.rotation, old.state.position).value(), tick + 1));
            std::erase_if(earners, [&](const auto& earner) {
                // WIS-01: the next level's stream is event-styled (or absent): the replacement pays only once its own
                // trigger fires, so the old source's earner entry (triggered or not) ends with the old unit.
                return earner.first == held.station && impl_->economy.earner_stream(menu->next_level) == nullptr;
            });
            for (auto& earner : earners) if (earner.first == held.station) earner.first = replacement_id;
            // WPR-56 (project), FL-02/08: reconcile by squadron type, never by an old entry index.
            const auto prior_hangar = spawners.find(held.station);
            const auto* old_hangar = prior_hangar != spawners.end() && prior_hangar->second.selected_tech
                ? squadron_table.find_spawner_at_tech(old.state.type_id, old.state.owner, *prior_hangar->second.selected_tech)
                : squadron_table.find_spawner(old.state.type_id, old.state.owner);
            const auto owner_account = std::find_if(ledgers.begin(), ledgers.end(), [&](const auto& row) {
                return row.player == old.state.owner;
            });
            const auto selected_tech = squadron_table.tech_spawners.contains(menu->next_level)
                ? std::optional<std::uint32_t>{owner_account == ledgers.end() ? 0U : std::min(owner_account->tech_level, 6U)}
                : std::nullopt;
            const auto* new_hangar = selected_tech
                ? squadron_table.find_spawner_at_tech(menu->next_level, old.state.owner, *selected_tech)
                : squadron_table.find_spawner(menu->next_level, old.state.owner);
            // WFO-12: a station born during object service waits for a subsequent traversal.
            auto next_hangar = initial_spawner(impl_->setup.seed, frame + 1, replacement_id);
            next_hangar.selected_tech = selected_tech;
            if (new_hangar != nullptr) {
                next_hangar.ready = true;
                next_hangar.next_spawn_frame = frame;
                for (const auto& entry : new_hangar->entries) {
                    auto remaining = entry.reserve < 0 ? unlimited_reserve : entry.reserve + entry.starting;
                    const auto prior = spawners.find(held.station);
                    if (remaining != unlimited_reserve && old_hangar != nullptr && prior != spawners.end() && prior->second.ready) {
                        const auto match = std::find_if(old_hangar->entries.begin(), old_hangar->entries.end(),
                            [&](const SpawnEntryProfile& previous_entry) { return previous_entry.squadron == entry.squadron; });
                        // FL-02: authored negative reserves are all unlimited; only finite profiles have a spent budget.
                        if (match != old_hangar->entries.end() && match->reserve >= 0) {
                            const auto slot = static_cast<std::size_t>(match - old_hangar->entries.begin());
                            if (slot < prior->second.entries.size()) remaining = std::max(0,
                                remaining - (match->reserve + match->starting - prior->second.entries[slot].remaining));
                        }
                    }
                    next_hangar.entries.push_back({0, remaining});
                }
            }
            for (const auto& [id, previous_mind] : minds) {
                if (previous_mind.spawner != held.station) continue;
                auto& mind = minds.at(id);
                const auto match = new_hangar != nullptr ? std::find_if(new_hangar->entries.begin(), new_hangar->entries.end(),
                    [&](const SpawnEntryProfile& entry) { return entry.squadron == mind.squadron_type; }) : std::vector<SpawnEntryProfile>::const_iterator{};
                if (new_hangar == nullptr || match == new_hangar->entries.end()) {
                    mind.spawner = invalid_entity_id; mind.entry = 0;
                } else {
                    mind.spawner = replacement_id;
                    mind.entry = static_cast<std::uint32_t>(match - new_hangar->entries.begin());
                    ++next_hangar.entries[mind.entry].alive;
                }
            }
            if (const auto prior = spawners.find(held.station); prior != spawners.end()) {
                // WSL-19: launched single ships stay linked to the replacement station's matching ship entry.
                if (new_hangar != nullptr) for (const auto& ship : prior->second.ships) {
                    const auto live = std::find_if(survivors.begin(), survivors.end(),
                        [&](const LiveUnit& unit) { return unit.state.entity_id == ship.id; });
                    if (live == survivors.end()) continue;
                    const auto match = std::find_if(new_hangar->entries.begin(), new_hangar->entries.end(),
                        [&](const SpawnEntryProfile& entry) { return entry.ship && entry.squadron == live->state.type_id; });
                    if (match == new_hangar->entries.end()) continue;
                    const auto slot = static_cast<std::uint32_t>(match - new_hangar->entries.begin());
                    next_hangar.ships.push_back({ship.id, slot});
                    ++next_hangar.entries[slot].alive;
                }
                spawners.erase(prior);
            }
            if (new_hangar != nullptr) spawners.emplace(replacement_id, std::move(next_hangar));
            // 6. The presentation event moves selection and provides the faction sound trigger.
            events.push_back(Event{tick, EventKind::station_replaced, old.state.owner, replacement_id, held.station});
            const std::array<EntityId, 1> created{replacement_id};
            if (auto defaults = request_survivor_defaults(created); !defaults) return defaults;
        }
    }

    return core::Result<void>::success();
}

// WIS-01..03: an event-styled stream's source becomes an earner when its trigger passes the gates the retail
// manager applies in order: style, enabled, handler (no target object for these streams). One source starts once.
void session_detail::Tick::start_event_streams(std::vector<std::pair<EntityId, PlayerId>>& earners) {
    if (income_triggers_.empty()) return;
    for (const auto& [id, trigger, has_target_object] : income_triggers_) {
        const auto* source = survivor(id);
        const auto* stream = source != nullptr ? impl_->economy.stream(source->state.type_id) : nullptr;
        if (stream == nullptr || !income_event_admits(*stream, trigger, has_target_object)) continue;
        if (!named_ability_enabled(named_ability_locks_, source->state.owner, source->state.type_id, stream->name,
                stream->initially_enabled)) continue;
        if (std::any_of(earners.begin(), earners.end(), [&](const auto& entry) { return entry.first == id; })) continue;
        earners.emplace_back(id, source->state.owner);
    }
    income_triggers_.clear();
}

core::Result<void> session_detail::Tick::economy() {
    auto& arrivals = staging_.value().arrivals.value();
    auto& ledgers = staging_.value().ledgers.value();
    auto& shares = staging_.value().shares.value();
    auto& earners = staging_.value().earners.value();
    auto& next_id = staging_.value().next_id.value();
    auto& production_census_visits = tracked_.value().production_census_visits.value();
    auto& survivors = surviving_.value().survivors.value();
    // #530 economy service (PU-02 to PU-05, PU-16, PU-18): serial per economy player, after the
    // frame's commands and destructions. It visits the few income stations, queue entries and
    // population shares, never every unit.
    std::erase_if(earners, [&](const auto& entry) {
        const auto* source = survivor(entry.first);
        return source == nullptr || impl_->economy.stream(source->state.type_id) == nullptr;
    });
    start_event_streams(earners);
    // G-05 / LC-50: a contained land member still counts while off the live roster.
    std::erase_if(shares, [&](const auto& entry) {
        return survivor(entry.first) == nullptr && !(impl_->land && impl_->land->garrison_hiding(entry.first));
    });
    std::erase_if(arrivals, [&](const auto& entry) { return survivor(entry.first) == nullptr; });
    std::erase_if(staging_->departures, [&](const auto& entry) { return survivor(entry.first) == nullptr; });
    std::erase_if(staging_->sensor_jams, [&](const auto& entry) { return survivor(entry.first) == nullptr; });
    // WPR-33/55: queues reuse flat partition scratch; buys shared one census with ordered deltas.
    const bool queued_production = std::any_of(ledgers.begin(), ledgers.end(), [&](const PlayerEconomy& ledger) {
        return std::any_of(ledger.queues.begin(), ledger.queues.end(), [&](const auto& queue) {
            return std::any_of(queue.begin(), queue.end(), [&](const QueueEntry& entry) {
                const auto* station = survivor(entry.station);
                const auto* option = station != nullptr ? impl_->build_option(*station, ledger.player, entry.type) : nullptr;
                return option != nullptr && (option->requirements.current_player || option->requirements.current_allies
                    || !option->requirements.prerequisites.empty());
            });
        });
    });
    if (queued_production) {
        const auto counted = impl_->count_owned(survivors, executor);
        if (!counted) return core::Result<void>::failure(counted.error());
        count_destruction_birth_ownership();
        production_census_visits += survivors.size();
    }
    static_cast<void>(impl_->prune_upgrade_holders(ledgers, survivors));
    // MAT-15: the attract's destroyed objects rejoin their owners' pools, in destruction order, before this
    // frame's production completes. An owner without an account (neutral objects) returns nothing.
    for (const auto& returned : pool_returns_) {
        const auto account = std::find_if(ledgers.begin(), ledgers.end(),
            [&](const PlayerEconomy& entry) { return entry.player == returned.owner; });
        if (account == ledgers.end()) continue;
        account->pool.push_back(returned.type);
        account->pool_tokens.push_back(account->next_pool_token++);
        ++account->pool_version;
        ++account->pool_additions;
        account->pool_addition_frame = tick;
    }
    // WPR-22 step 5: every allied player of the buyer's faction is set to the buyer's level plus one, capped per
    // account. After a loss (WPR-87) allies can stand at different levels, so this is not one step up for each.
    const auto increase_tech = [&](const PlayerEconomy& buyer) {
        const auto level = buyer.tech_level + 1;
        for (auto& account : ledgers) {
            if (!impl_->allied(buyer.player, account.player)
                || impl_->player_of(buyer.player)->faction_id != impl_->player_of(account.player)->faction_id) continue;
            account.tech_level = std::min(level, impl_->economy.player(account.player)->max_tech);
        }
    };
    bool upgrade_ids_exhausted = false;
    const auto modifier_service = impl_->service_income_modifiers(ledgers, survivors, earners, tick, executor, named_ability_locks_);
    if (!modifier_service) return modifier_service;
    std::array<std::optional<core::Diagnostic>, tick_partition_count> income_errors{};
    // WBP-22/23/26, PU-02..04: workers read live ownership and standing bonuses once
    // per source. Retained disjoint outputs keep this phase allocation-free after warm-up.
    auto& payments = impl_->income_payments;
    // WPR-15/16: an income upgrade held by its station is a source after the unit earners, in ledger
    // order. It was created by a queue completion after an earlier frame's income pass, so it first pays
    // on the next pass; the holder's removal retires it (prune_upgrade_holders above).
    auto& held_sources = impl_->income_upgrade_sources;
    held_sources.clear();
    for (const auto& account : ledgers) {
        for (const auto& held : account.completed) {
            // A level-up object is replaced by its next-level station (station_upgrades runs first), so it
            // is not a held income source.
            const auto* upgrade = impl_->economy.upgrade(held.type);
            if (upgrade != nullptr && upgrade->level_up) continue;
            // WIS-01: an event-styled stream pays only once triggered; no trigger reaches a held upgrade (unverified in
            // retail, see WIS-05), so none pays from the held list.
            if (impl_->economy.earner_stream(held.type) != nullptr) held_sources.emplace_back(account.player, held.type);
        }
    }
    const auto source_count = earners.size() + held_sources.size();
    payments.resize(source_count);
    // PU-05/09: the recipients of one stream, from its owner, the stream's sharing policy and the amount.
    const auto settle = [&](const IncomeProfile& stream, const PlayerId owner, std::int64_t amount,
        const std::size_t partition) -> IncomePayment {
        std::int64_t recipients = 1;
        if (stream.split_with_allies) {
            recipients = 0;
            for (const auto& ledger : ledgers) recipients += impl_->allied(owner, ledger.player) ? 1 : 0;
        }
        auto owner_amount = amount;
        if (stream.split_favors_owner) {
            // PU-09: the remainder divisor includes the owner, who receives only
            // its reserved fraction. This policy takes precedence over full sharing.
            if (amount <= 0) { amount = 0; owner_amount = 0; }
            else {
                const auto reserved = math::multiply(math::Fixed::from_raw(amount), stream.owner_income_percentage);
                if (!reserved) { income_errors[partition] = reserved.error(); return {owner, 0, false, 0}; }
                owner_amount = std::clamp(reserved.value().raw(), std::int64_t{0}, amount);
                amount = recipients != 0 ? (amount - owner_amount) / recipients : 0;
            }
        } else if (stream.split_with_allies && !stream.full_amount_to_everyone) {
            if (recipients != 0) amount /= recipients;
            owner_amount = amount;
        }
        return {owner, amount, stream.split_with_allies, owner_amount};
    };
    const auto source_payments = [&](const std::size_t partition) {
        const auto range = partition_range(partition, source_count);
        for (auto index = range.begin; index < range.end; ++index) {
            if (index >= earners.size()) {
                const auto& [owner, type] = held_sources[index - earners.size()];
                const auto* stream = impl_->economy.stream(type);
                payments[index] = {owner, 0, false, 0};
                if (!stream->automatic || !named_ability_enabled(named_ability_locks_, owner, type, stream->name,
                    stream->initially_enabled)) continue;
                auto amount = stream->per_frame.raw();
                for (const auto& bonus : stream->bonuses) {
                    // Unverified (no debug-build evidence): an upgrade object has no hardpoints, so only a bonus that is always on
                    // counts; loaded bonuses are named, so the unnamed branch is reached only by synthetic profiles.
                    const bool standing = !bonus.name.empty() ? bonus.automatic
                        && named_ability_enabled(named_ability_locks_, owner, type, bonus.name, bonus.initially_enabled)
                        : bonus.automatic && bonus.initially_enabled && bonus.hardpoint == always_on;
                    if (standing) amount += bonus.per_frame.raw();
                }
                payments[index] = settle(*stream, owner, amount, partition);
                if (income_errors[partition]) break;
                continue;
            }
            const auto* source = survivor(earners[index].first);
            const auto* stream = impl_->economy.stream(source->state.type_id);
            payments[index] = {source->state.owner, 0, false, 0};
            if (!stream->automatic || !named_ability_enabled(named_ability_locks_, source->state.owner,
                source->state.type_id, stream->name, stream->initially_enabled)) continue;
            auto amount = stream->per_frame.raw();
            const auto* hull = impl_->health_profile(*source);
            for (const auto& bonus : stream->bonuses) {
                // PU-08/WHD-05: loaded names use the retained owner/type lock. Unnamed
                // synthetic profiles retain their direct hardpoint predicate.
                const bool standing = !bonus.name.empty() ? bonus.automatic
                    && named_ability_enabled(named_ability_locks_, source->state.owner,
                        source->state.type_id, bonus.name, bonus.initially_enabled)
                    : bonus.automatic && bonus.initially_enabled && (bonus.hardpoint == always_on
                    || (source->durability && hull != nullptr && bonus.hardpoint < hull->hardpoints.size()
                        && !hardpoint_destroyed(*hull, *source->durability, bonus.hardpoint)
                        && !hardpoint_disabled(*source->durability, bonus.hardpoint)));
                if (standing) amount += bonus.per_frame.raw();
            }
            if (!impl_->income_category_parts.empty()) {
                const auto count = impl_->income_category_parts.size() / tick_partition_count;
                auto categories = std::span(impl_->income_category_parts).subspan(partition * count, count);
                impl_->reduce_income(ledgers, source->state.entity_id, categories);
                const bool modified = std::any_of(categories.begin(), categories.end(), [](const IncomeCategory& category) {
                    return std::any_of(category.winners.begin(), category.winners.end(), [](const auto& winner) { return winner.has_value(); });
                });
                if (modified) {
                    const auto bonus = math::Fixed::from_raw(amount - stream->per_frame.raw());
                    const auto rate = modified_income_per_frame(stream->base_value, stream->interval_seconds, categories);
                    if (!rate) { income_errors[partition] = rate.error(); break; }
                    const auto total = math::add(rate.value(), bonus);
                    if (!total) { income_errors[partition] = total.error(); break; }
                    amount = total.value().raw();
                }
            }
            payments[index] = settle(*stream, source->state.owner, amount, partition);
            if (income_errors[partition]) break;
        }
    };
    if (source_count != 0) {
        const auto paid = executor.execute_phase("income-sources", tick_partition_count,
            [&source_payments](const std::size_t partition) { source_payments(partition); });
        if (!paid) return core::Result<void>::failure(paid.error());
    }
    for (const auto& error : income_errors) if (error) return core::Result<void>::failure(*error);
    // Ordered ledger commit over the few players and admitted sources, not world entities.
    for (std::size_t index = 0; index < earners.size(); ++index) earners[index].second = payments[index].owner;
    // What one payment gives one account, or nothing when it is not a recipient.
    const auto received = [&](const IncomePayment& payment, const PlayerId account) -> std::optional<math::Fixed> {
        if (payment.owner != account && (!payment.split || !impl_->allied(payment.owner, account))) return std::nullopt;
        return math::Fixed::from_raw(payment.owner == account ? payment.owner_amount : payment.amount);
    };
    // PU-06, WBF-23: the losing-team bonus follows from this frame's stream payments, the standing star bases and who is beaten.
    auto& team_income = impl_->team_income;
    team_income.clear();
    if (impl_->economy.losing_team_bonus.raw() > 0) {
        const bool needs_starbase = impl_->setup.domain == BattleDomain::space;
        std::vector<PlayerId> base_owners;
        if (needs_starbase) for (const auto& unit : survivors) {
            const auto* profile = impl_->combat.find(unit.state.type_id);
            if (profile != nullptr && profile->star_base
                && std::find(base_owners.begin(), base_owners.end(), unit.state.owner) == base_owners.end())
                base_owners.push_back(unit.state.owner);
        }
        for (const auto& ledger : ledgers) {
            math::Fixed income{};
            for (const auto& payment : payments) {
                const auto amount = received(payment, ledger.player);
                if (!amount) continue;
                const auto sum = math::add(income, *amount);
                if (!sum) return core::Result<void>::failure(sum.error());
                income = sum.value();
            }
            // The present alliances, which are those of the streams.
            const auto side = std::find_if(impl_->snapshot_players.begin(), impl_->snapshot_players.end(),
                [&](const SnapshotPlayer& player) { return player.player_id == ledger.player; });
            if (side == impl_->snapshot_players.end()) continue;
            const bool beaten = impl_->beaten_players.contains(ledger.player); // land only; leaving the battle does not beat anybody
            const bool starbase = std::any_of(base_owners.begin(), base_owners.end(),
                [&](const PlayerId owner) { return impl_->allied(owner, ledger.player); });
            team_income.push_back({ledger.player, side->team_id, income, beaten, starbase, {}});
        }
        if (const auto shared = share_losing_team_bonus(team_income, impl_->economy.losing_team_bonus, needs_starbase); !shared)
            return core::Result<void>::failure(shared.error());
    }
    for (auto& ledger : ledgers) {
        const auto player = impl_->economy.player_at(ledger.player, tick);
        for (const auto& payment : payments) {
            const auto amount = received(payment, ledger.player);
            if (!amount) continue;
            const auto balance = change_credits(ledger, *player, *amount);
            if (!balance) return core::Result<void>::failure(balance.error());
        }
        // The bonus comes after the streams and before production, which may spend it (PU-15).
        for (const auto& row : team_income) {
            if (row.player != ledger.player || row.bonus.raw() <= 0) continue;
            if (const auto balance = change_credits(ledger, *player, row.bonus); !balance)
                return core::Result<void>::failure(balance.error());
        }
        // PU-18: an entry whose station is gone or no longer offers its type is dropped.
        const auto produced = service_production(ledger, *player, tick,
            [&](const QueueEntry& entry) {
                const auto* station = survivor(entry.station);
                const auto* option = station != nullptr ? impl_->build_option(*station, ledger.player, entry.type) : nullptr;
                const bool allowed = option != nullptr && production_allowed(*option, false,
                    [&](const TypeId type) { return impl_->production_counts(ledger.player, type, ledgers); });
                // WPR-20/31: validity removal goes through the same local cancel feedback.
                if (!allowed) pending_economy_cues_.push_back({ledger.player, entry.type, tick, BattleEconomyCue::Kind::cancelled});
                return allowed;
            },
            [&](const QueueEntry& entry) {
                const auto* station = survivor(entry.station);
                const auto* option = station != nullptr ? impl_->build_option(*station, ledger.player, entry.type) : nullptr;
                return option != nullptr ? option->kind : BuildKind::unit;
            },
            [&](const QueueEntry& entry) {
                if (impl_->setup.controllers && entry.controller_seat.value != 0
                    && !ledger.pool_tokens.empty()) {
                    const auto* station = survivor(entry.station);
                    const auto* option = station != nullptr ? impl_->build_option(*station, ledger.player, entry.type) : nullptr;
                    if (option != nullptr && option->kind == BuildKind::unit)
                        ledger.pool_controllers.emplace(ledger.pool_tokens.back(), entry.controller_seat);
                }
                const auto* upgrade = impl_->economy.upgrade(entry.type);
                pending_productions_.push_back({ledger.player, entry.type, tick});
                if (upgrade == nullptr) return;
                if (!ledger.completed.empty()) {
                    if (next_id == invalid_entity_id || next_id == std::numeric_limits<EntityId>::max()) {
                        upgrade_ids_exhausted = true;
                        return;
                    }
                    auto& held = ledger.completed.back();
                    held.object = next_id++;
                    if (upgrade->level_up) {
                        // WSL-31: code interval 2; initial deadline includes both endpoints.
                        CombatRandom phase(impl_->setup.seed, tick, held.object, station_upgrade_phase_slot);
                        held.level_up_service_frame = tick + phase.uniform(0, 2);
                    }
                }
                // WPR-22 steps 4 and 5, before the next queue entry becomes front.
                if (upgrade->removes_previous != 0) for (auto& account : ledgers) {
                    if (impl_->allied(ledger.player, account.player)) {
                        std::erase_if(account.completed, [&](const CompletedBuild& held) {
                            if (held.type != upgrade->removes_previous) return false;
                            impl_->retire_income_modifier(account, held);
                            impl_->lose_tech(account, held); // WPR-87: the replaced card is destroyed first
                            return true;
                        });
                    }
                }
                if (upgrade->increments_tech) increase_tech(ledger);
            },
            // PU-15: a human's entries are billed as they build; an AI's reservation already paid (WAS-26).
            [&](const QueueEntry& entry) -> std::optional<math::Fixed> {
                if (player->ai || !impl_->economy.pay_as_you_go) return std::nullopt;
                const auto* station = survivor(entry.station);
                const auto* option = station != nullptr ? impl_->build_option(*station, ledger.player, entry.type) : nullptr;
                return option != nullptr ? std::optional{option->price} : std::nullopt;
            });
        if (!produced) return produced;
    }

    if (upgrade_ids_exhausted) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
            "upgrade object ID space exhausted"));
    }
    // WFO-31/WBP-45: queue-created objects activate after current income, before
    // ordinary services in the next traversal. Activation never repays earlier frames.
    const auto activated_modifiers = impl_->service_income_modifiers(ledgers, survivors, earners, tick, executor, named_ability_locks_, true);
    if (!activated_modifiers) return activated_modifiers;

    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::bonuses() {
    const auto& ledgers = staging_.value().ledgers.value();
    const auto& next_id = staging_.value().next_id.value();
    const auto& events = impacts_.value().events.value();
    auto& instances = systems_.value().instances.value();
    auto& survivors = surviving_.value().survivors.value();
    // WPR-51: existing and newly created units, on disjoint partition slots.
    bonuses_.emplace();
    if (survivors.size() != impl_->concentrate_service_census
        || (!survivors.empty() && survivors.back().state.entity_id != impl_->concentrate_service_last_id)) {
        if (auto serviced = impl_->service_concentrate(survivors, tick, executor); !serviced) return serviced;
    }
    const auto& sources_changed = bonuses_.value().sources_changed.emplace(std::any_of(ledgers.begin(), ledgers.end(), [&](const PlayerEconomy& account) {
        const auto old = std::find_if(impl_->ledgers.begin(), impl_->ledgers.end(),
            [&](const PlayerEconomy& previous) { return previous.player == account.player; });
        return old == impl_->ledgers.end() || old->completed.size() != account.completed.size()
            || !std::equal(old->completed.begin(), old->completed.end(), account.completed.begin(),
                [](const CompletedBuild& before, const CompletedBuild& after) {
                    return before.type == after.type && before.station == after.station && before.object == after.object;
                });
    }));
    auto& bonus_profile_evaluations = bonuses_.value().bonus_profile_evaluations.emplace(0);
    const bool campaign_birth = impl_->economy.campaign && std::any_of(events.begin(), events.end(),
        [](const auto& event) { return event.kind == EventKind::order_accepted && event.order == OrderKind::reinforce; });
    const bool command_events = !impl_->economy.command_bonuses.empty()
        && (next_id != impl_->next_id || survivors.size() != impl_->handles.size() || campaign_birth);
    if (command_events) {
        // WBR-01/05: the staged accounts, so a held reveal upgrade counts from the tick that completes, replaces or loses it.
        auto ledger = impl_->update_command_ledger(survivors, campaign_birth ? 0 : impl_->next_id, executor,
            &ledgers, {}, &named_ability_locks_);
        if (!ledger) return core::Result<void>::failure(ledger.error());
        bonuses_.value().command_ledger.emplace(std::move(ledger).value());
    }
    const bool command_sources_changed = command_events && (bonuses_.value().command_ledger->sources.size() != impl_->command_ledger.sources.size()
        || !std::equal(bonuses_.value().command_ledger->sources.begin(), bonuses_.value().command_ledger->sources.end(),
            impl_->command_ledger.sources.begin(), [](const auto& before, const auto& after) {
                return before.id == after.id && before.profile == after.profile;
            }));
    if (!impl_->bonus_categories.empty() && (sources_changed || next_id != impl_->next_id || command_events || campaign_birth)) {
        std::map<EntityId, TypeId> containers;
        if (sources_changed) for (const auto& account : ledgers) for (const auto& object : account.completed) {
            if (const auto* station = survivor(object.station)) containers.emplace(object.station, station->state.type_id);
        }
        // Rebuild once per source change, by player/type; births only read the cached result.
        if (sources_changed) {
            const auto profiles = impl_->build_bonus_profiles(ledgers, containers, executor);
            if (!profiles) return core::Result<void>::failure(profiles.error());
            bonus_profile_evaluations = impl_->ownership_keys.size();
        }
        std::array<std::optional<core::Diagnostic>, tick_partition_count> bonus_errors{};
        const auto first_bonus_unit = sources_changed || command_sources_changed || campaign_birth ? std::size_t{0} : static_cast<std::size_t>(
            std::lower_bound(survivors.begin(), survivors.end(), impl_->next_id,
                [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; }) - survivors.begin());
        const bool shared_modifiers = !impl_->economy.command_bonuses.empty() || !impl_->concentrate_effects.empty();
        if (shared_modifiers) {
            const auto& ledger = bonuses_.value().command_ledger ? *bonuses_.value().command_ledger : impl_->command_ledger;
            const auto changed = impl_->apply_command_bonuses(survivors, ledger, ledgers,
                sources_changed || command_sources_changed || campaign_birth ? 0 : impl_->next_id, executor);
            if (!changed) return changed;
        }
        const auto applied = executor.execute_phase("upgrade-bonuses", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, survivors.size() - first_bonus_unit);
            const auto categories = std::span(impl_->bonus_parts).subspan(partition * impl_->bonus_categories.size(), impl_->bonus_categories.size());
            for (auto offset = range.begin; offset < range.end; ++offset) {
                const auto index = first_bonus_unit + offset;
                auto& unit = survivors[index];
                if (!shared_modifiers) {
                    const auto bonuses = impl_->bonuses_for(unit, !sources_changed);
                    if (unit.upgrade_bonuses == bonuses && !sources_changed) continue;
                    const auto retained = impl_->handles.contains(unit.state.entity_id)
                        ? impl_->profile_bonuses({unit.state.owner, unit.state.type_id}, ledgers, containers, categories, true, true)
                        : CombatBonuses{};
                    const auto removed = impl_->apply_bonuses(unit, retained, Impl::BonusAdjustment::loss);
                    if (!removed) { bonus_errors[partition] = removed.error(); break; }
                    const auto changed = impl_->apply_bonuses(unit, bonuses, Impl::BonusAdjustment::gain);
                    if (!changed) { bonus_errors[partition] = changed.error(); break; }
                }
                // WWP-73: modifier publication retains the banked frame already used by weapons.
                const auto transform = unit_transform(unit);
                if (!transform) { bonus_errors[partition] = transform.error(); break; }
                instances[index] = impl_->instance_for(unit, transform.value(), tick + 1);
            }
        });
        if (!applied) return core::Result<void>::failure(applied.error());
        for (const auto& error : bonus_errors) if (error) return core::Result<void>::failure(*error);
    }

    const auto& current_command_ledger = bonuses_->command_ledger ? *bonuses_->command_ledger : impl_->command_ledger;
    if (auto refreshed = impl_->refresh_concentrate_bonuses(survivors, current_command_ledger, ledgers, executor); !refreshed) return refreshed;
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical
