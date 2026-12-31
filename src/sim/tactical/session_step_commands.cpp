#include "eawr/core/load_profile.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/sim/tactical/session.hpp"

#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/pathfind.hpp"
#include "eawr/sim/tactical/tsw.hpp"
#include "eawr/sim/math/trig.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "blast_internal.hpp"
#include "fighters_internal.hpp"
#include "motion_internal.hpp"
#include "orders_internal.hpp"
#include "staging.hpp"
#include "session_cmd.hpp"
#include "session_services.hpp"
#include "tactical_internal.hpp"

#include "../../../third_party/entt/single_include/entt/entt.hpp"

#include <algorithm>
#include <array>
#include "diagnostic_timer.hpp"
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <deque>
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

bool placed_story(const PlayerCommand& command) {
    const auto* story = std::get_if<ScriptStoryPayload>(&command.payload);
    return story != nullptr && story->placed;
}

// WST-55: the order a tick's commands run in when it holds placed story commands; empty when it holds none, and they run by
// player and sequence. Only the serial command phase of a story battle builds it.
std::vector<const PlayerCommand*> placed_order(const std::map<CommandKey, PlayerCommand>& queued, const std::uint64_t tick) {
    std::vector<std::uint64_t> places;
    for (auto row = queued.begin(); row != queued.end() && row->first.tick == tick; ++row)
        if (placed_story(row->second)) places.push_back(row->first.sequence);
    if (places.empty()) return {};
    std::sort(places.begin(), places.end());
    std::vector<std::tuple<std::ptrdiff_t, bool, const PlayerCommand*>> rows; // the placed commands before it, then by key
    for (auto row = queued.begin(); row != queued.end() && row->first.tick == tick; ++row)
        rows.emplace_back(std::lower_bound(places.begin(), places.end(), row->first.sequence) - places.begin(), placed_story(row->second), &row->second);
    std::stable_sort(rows.begin(), rows.end(), [](const auto& left, const auto& right) {
        return std::pair(std::get<0>(left), std::get<1>(left)) < std::pair(std::get<0>(right), std::get<1>(right));
    });
    std::vector<const PlayerCommand*> order;
    order.reserve(rows.size());
    for (const auto& row : rows) order.push_back(std::get<2>(row));
    return order;
}

} // namespace

core::Result<void> TacticalSession::Impl::restore_difficulty() {
    // At load the factory has submitted the entire sealed log. Ignore the pending suffix and
    // use the same cross-player order as live play if a tick contains several switches.
    std::map<PlayerId, const ScriptStoryPayload*> last;
    for (auto first = pending.begin(); first != pending.end() && first->first.tick < completed_tick;) {
        const auto tick = first->first.tick;
        auto end = first;
        bool switches = false;
        while (end != pending.end() && end->first.tick == tick) {
            const auto* row = std::get_if<ScriptStoryPayload>(&end->second.payload);
            if (row && row->action == StoryCommand::switch_control) switches = true;
            ++end;
        }
        if (switches) {
            const auto remember = [&](const PlayerCommand& command) {
                const auto* row = std::get_if<ScriptStoryPayload>(&command.payload);
                if (row && row->action == StoryCommand::switch_control) last[row->player] = row;
            };
            const std::map<CommandKey, PlayerCommand> frame(first, end);
            const auto order = placed_order(frame, tick);
            if (order.empty()) for (auto it = first; it != end; ++it) remember(it->second);
            else for (const auto* row : order) remember(pending.at(row->key));
        }
        first = end;
    }
    for (const auto& [player, command] : last)
        if (auto bound = switch_difficulty(*command, nullptr); !bound) return bound;
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::service_retreat_flight(UnitStage& staged,
    std::vector<Event>& events, std::vector<UnitState>& killed) {
    if (impl_->setup.domain != BattleDomain::space) return core::Result<void>::success();
    // WR-50..52 / FC-R02: service once per active tactical frame, independently of client traffic.
    if (impl_->retreat && pending_retreat_.phase == RetreatPhase::escaping && !pending_outcome_) {
        const auto issuer = pending_retreat_.player;
        const auto frame_sample = pending_retreat_.cinematic_frame;
        const auto seat = std::lower_bound(impl_->setup.cinematic_seats.begin(), impl_->setup.cinematic_seats.end(), issuer,
            [](const auto& row, const PlayerId player) { return row.player < player; });
        const bool enabled = seat == impl_->setup.cinematic_seats.end() || seat->player != issuer || seat->cinematics_enabled;
        const auto effect = tactical::service_retreat_flight(pending_retreat_, enabled, frame_sample);
        if (effect.completed) {
            auto actors = impl_->retreat_actors(&staged);
            for (auto& actor : actors) actor.live = staged.find(actor.id) != staged.end()
                && std::find(pending_retreat_.actors.begin(), pending_retreat_.actors.end(), actor.id) != pending_retreat_.actors.end();
            auto attrition = retreat_attrition(actors, issuer, impl_->retreat->attrition_factor, impl_->retreat->protection, [&]() {
                // The world's stream algorithm: one word per qualified WGT-36 actor.
                pending_rng_ += 0x9e3779b97f4a7c15ULL;
                auto word = pending_rng_;
                word = (word ^ (word >> 30U)) * 0xbf58476d1ce4e5b9ULL;
                word = (word ^ (word >> 27U)) * 0x94d049bb133111ebULL;
                return static_cast<std::uint32_t>((word ^ (word >> 31U)) & 32767U);
            });
            if (!attrition) return core::Result<void>::failure(attrition.error());
            for (const auto id : attrition.value().destroyed) std::erase(pending_retreat_.actors, id);
            const auto winner = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(),
                [&](const auto& row) { return row.commandable() && !impl_->allied(issuer, row.player_id); });
            if (winner == impl_->setup.players.end()) return core::Result<void>::failure(detail::diagnostic(
                diagnostic_codes::invalid_setup, "completed retreat has no enemy contender"));
            pending_outcome_ = BattleOutcome{VictoryCondition::enemies_retreated, winner->player_id,
                winner->team_id, tick, 0, tick};
            pending_victory_event_ = Event{tick, EventKind::victory, winner->player_id};
        }
        // WR-51/53: sparse lifecycle commit over the ending player's live roster.
        // Escaped actors remain persistent survivors. Ordinary death notifications
        // account for stations and the unescaped remainder exactly once.
        // WR-85: craft depart with their escaping squadron. Build this membership
        // only at the terminal lifecycle barrier, after squadron attrition.
        std::set<EntityId> escaped;
        if (effect.completed) {
            escaped.insert(pending_retreat_.actors.begin(), pending_retreat_.actors.end());
            for (const auto& squadron : impl_->squadrons) if (escaped.contains(squadron.container))
                escaped.insert(squadron.members.begin(), squadron.members.end());
        }
        if (effect.destroy_stations || effect.completed) for (auto at = staged.begin(); at != staged.end();) {
            const auto& unit = at->second;
            const bool station = std::binary_search(impl_->victory.starbase_types.begin(), impl_->victory.starbase_types.end(), unit.state.type_id);
            if (unit.state.owner != issuer || !(effect.destroy_stations ? station : !escaped.contains(at->first))) { ++at; continue; }
            // RP-09 / FS-R06: a station destroyed by the retreat creates its authored explosion first, a real
            // projectile at its position (the shooter is the station itself): its blast damages what is near.
            if (effect.destroy_stations) if (const auto* profile = impl_->combat.find(unit.state.type_id); profile && profile->retreat_explosion) {
                auto origin = unit.state.position;
                auto height = math::add(origin.z, profile->ranged_target_z_adjust);
                if (!height) return core::Result<void>::failure(height.error());
                origin.z = height.value();
                auto matrix = math::to_matrix(unit.state.rotation, origin);
                if (!matrix) return core::Result<void>::failure(matrix.error());
                auto aim = math::transform_point(matrix.value(), {math::Fixed::from_raw(math::Fixed::scale), {}, {}});
                if (!aim) return core::Result<void>::failure(aim.error());
                CombatEvent shot;
                shot.tick = tick; shot.shooter = unit.state.entity_id;
                shot.weapon = retreat_explosion_slot_flag;
                shot.target_hardpoint = no_hardpoint; shot.origin = origin; shot.aim = aim.value();
                auto projectile = detail::launch_projectile(shot, *profile->retreat_explosion, unit.state.owner,
                    true, flights_.value().next_projectile.value()++, {}, {});
                if (!projectile) return core::Result<void>::failure(projectile.error());
                impacts_.value().projectiles.value().push_back(std::move(projectile).value());
            }
            events.push_back(destruction_event(tick, EventKind::unit_destroyed, unit.state));
            killed.push_back(unit.state); impl_->adjust_owned(unit.state, false);
            staged.erase(at); ++at;
        }
    }

    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::retreat_service() {
    if (impl_->setup.domain != BattleDomain::space) return core::Result<void>::success();
    if (!impl_->retreat || (pending_retreat_.phase != RetreatPhase::countdown
        && pending_retreat_.phase != RetreatPhase::escaping)) return core::Result<void>::success();
    auto& survivors = surviving_->survivors.value();
    auto& instances = systems_->instances.value();
    UnitStage staged(std::move(survivors));
    const auto survivor_count = staged.size();
    // FS-R02/04, FD-R04: one suffix after object deletion and before income.
    if (pending_retreat_.phase == RetreatPhase::countdown) {
        auto gate = impl_->retreat_gate(pending_retreat_.player); gate.battle_decided = pending_outcome_.has_value();
        gate.story_blocked = std::binary_search(story_world_.retreat_blocked.begin(), story_world_.retreat_blocked.end(), pending_retreat_.player);
        const auto actors = tick >= pending_retreat_.deadline ? impl_->retreat_actors(&staged) : std::vector<RetreatActor>{};
        service_retreat(impl_->retreat->rules, pending_retreat_, tick, gate, actors);
        if (pending_retreat_.phase == RetreatPhase::escaping) {
            // FC-R02 / FSC-R03: latch once at countdown expiry. Station death at
            // k181 cannot change the stored 15-second completion deadline.
            bool station{};
            for (const auto& [id, unit] : staged) {
                static_cast<void>(id);
                station = station || (unit.state.owner == pending_retreat_.player
                    && std::binary_search(impl_->victory.starbase_types.begin(), impl_->victory.starbase_types.end(), unit.state.type_id));
            }
            pending_retreat_.cinematic_duration = (station ? 15U : 5U) * logical_frames_per_second;
        }
    }
    if (pending_retreat_.phase == RetreatPhase::escaping) {
        if (auto serviced = service_retreat_flight(staged, impacts_->events.value(), impacts_->killed.value()); !serviced)
            return serviced;
    }
    if (staged.size() != survivor_count)
        std::erase_if(instances, [&](const auto& instance) { return staged.find(instance.entity_id) == staged.end(); });
    survivors = staged.release();
    return core::Result<void>::success();
}

void session_detail::Tick::register_jammer(const EntityId source, const bool active) {
    if (active) jammer_activations_.push_back(source);
    const auto& static_sources = targets_.value().world.value().value().static_projectile_defences;
    if (std::binary_search(static_sources.begin(), static_sources.end(), source)
        || std::find(created_static_defences_.begin(), created_static_defences_.end(), source) != created_static_defences_.end()) return;
    if (!active) { std::erase(projectile_defence_order_, source); return; }
    if (projectile_defence_order_.empty()) {
        projectile_defence_order_ = static_sources;
        for (const auto id : created_static_defences_)
            if (!std::binary_search(static_sources.begin(), static_sources.end(), id)) projectile_defence_order_.push_back(id);
    }
    if (std::find(projectile_defence_order_.begin(), projectile_defence_order_.end(), source) == projectile_defence_order_.end())
        projectile_defence_order_.push_back(source);
}

void session_detail::Tick::spawn_instant_ability(LiveUnit& source, const AbilityKind kind,
    const SpawnedAbilityProfile& spawn, const math::Vec3& position, const EntityId original_target) {
    impl_->construct_ability_projectiles(source, kind, spawn, position, original_target, tick,
        flights_.value().next_projectile.value(), impacts_.value().projectiles.value());
}

void TacticalSession::Impl::construct_ability_projectiles(const LiveUnit& source, const AbilityKind kind,
    const SpawnedAbilityProfile& spawn, const math::Vec3& position, const EntityId original_target,
    const std::uint64_t tick, std::uint64_t& next, std::vector<Projectile>& output) {
    const auto count = kind == AbilityKind::cluster_bomb ? spawn.ring_count : 1U;
    for (std::uint32_t bomb = 0; bomb < count; ++bomb) {
        Projectile projectile;
        projectile.id = next++;
        projectile.shooter = source.state.entity_id;
        projectile.owner = source.state.owner;
        projectile.weapon = object_weapon;
        projectile.target_hardpoint = no_hardpoint;
        projectile.position = position;
        projectile.damage = spawn.damage;
        projectile.damage_type = spawn.damage_type;
        projectile.shield_damage = spawn.shield_damage;
        projectile.hitpoint_damage = spawn.hitpoint_damage;
        projectile.blast = spawn.blast;
        if (kind == AbilityKind::cluster_bomb || kind == AbilityKind::fow_reveal_ping) {
            projectile.speed = spawn.speed;
            projectile.acceleration = spawn.acceleration;
            projectile.max_travel = spawn.max_travel;
            FlightState flight;
            flight.profile.kind = FlightKind::default_projectile;
            flight.profile.lifetime = spawn.lifetime;
            // WFP-03: the stock missing lifetime ends on the first flight service.
            // Zero is the equivalent threshold for our positive flight ages (WPJ-33).
            if (kind == AbilityKind::fow_reveal_ping
                && (!spawn.lifetime || spawn.lifetime->raw() < 0))
                flight.profile.lifetime = math::Fixed{};
            flight.origin = position;
            projectile.flight = flight;
            if (kind == AbilityKind::cluster_bomb) {
                // WCB-02: fixed authored order, a horizontal 200-unit ring (independent of Effective_Radius).
                const auto angle = math::Fixed::from_raw(static_cast<std::int64_t>(bomb) * math::Fixed::scale / count);
                const auto direction = math::sin_cos_turn(angle);
                projectile.step = {math::multiply(direction.cosine, spawn.speed).value(),
                    math::multiply(direction.sine, spawn.speed).value(), {}};
                projectile.yaw = math::Fixed::from_raw(static_cast<std::int64_t>(bomb) * 360 * math::Fixed::scale / count);
                const auto radius = math::Fixed::from_raw(200 * math::Fixed::scale);
                projectile.flight->aim = {math::add(position.x, math::multiply(direction.cosine, radius).value()).value(),
                    math::add(position.y, math::multiply(direction.sine, radius).value()).value(), position.z};
            }
        }
        // EUS-15: retained delayed-area input only; EUS-16 immediate hits resolve shooter.
        projectile.source_damage_factor = math::Fixed::from_raw(math::Fixed::scale + source.upgrade_bonuses[1].raw());
        ability_spawns.push_back({projectile.id, spawn.type, kind, source.state.owner, source.state.entity_id,
            position, source.state.rotation, kind == AbilityKind::fow_reveal_ping ? 0
                : tick + std::max<std::uint32_t>(1, spawn.countdown_frames), false,
            original_target == invalid_entity_id ? std::vector<WeakenRecipient>{}
                : std::vector<WeakenRecipient>{{original_target, 0}}});
        output.push_back(std::move(projectile));
    }
}

core::Result<void> session_detail::Tick::abilities_tracking() {
    auto& moving = gather_.value().moving.value();
    const auto& arrivals = staging_.value().arrivals.value();
    const auto& approaches = orders_.value().approaches.value();
    // Ability phase (#76, AB-11, AB-16, AB-41, AB-42): workers service each unit's abilities in its
    // own slot: time limits, lost engines, the damage-rate window and the DEFEND stand-in. The
    // serial commit lists, ascending, the moving ships whose speed multiplier changed: their move
    // plans again this tick, before the commands (AB-24).
    // IS-03, IS-05 (#561): the same phase ends each ion stun at its end frame.
    auto& replans = tracked_.value().replans.value();
    auto& self_destructs = tracked_.value().self_destructs.emplace();
    auto& lure_ends = tracked_.value().lure_ends.emplace();
    const bool timed_effect = std::any_of(moving.begin(), moving.end(), [](const LiveUnit& unit) {
        return unit.ion_stun.has_value() || unit.engines_recovered || unit.corrupt.has_value();
    });
    // WCC-82: the damage-rate window closes for every tracked unit (only those ever hold damage).
    const bool rate_closes = rate_window_closes(tick) && std::any_of(moving.begin(), moving.end(), [](const LiveUnit& unit) {
        return unit.durability && (unit.durability->window_damage.raw() != 0 || unit.durability->damage_rate.raw() != 0
            || !unit.durability->attackers.empty());
    });
    if (!impl_->abilities.profiles.empty() || timed_effect || rate_closes) {
        std::vector<std::uint8_t> speed_changed(moving.size());
        std::vector<std::uint8_t> jammer_ended(moving.size());
        std::vector<std::uint8_t> detonating(moving.size());
        std::vector<std::uint8_t> self_destruct_stops(moving.size());
        std::vector<std::uint8_t> lure_ended(moving.size());
        std::vector<std::uint8_t> mc30_fired(moving.size());
        std::vector<std::vector<Event>> plan_signals(moving.size()); // WAB-34
        // FC-58/UFS-27 post-movement proximity seam: immutable inputs use all objects'
        // post-movement positions; the original reads positions at each object's turn.
        // Workers write only their own script and slot.
        std::vector<UnitState> script_inputs;
        if (std::any_of(moving.begin(), moving.end(), [&](const LiveUnit& unit) {
                const auto* profile = impl_->abilities.find(unit.state.type_id);
                return profile && profile->mc30_script;
            })) {
            script_inputs.resize(moving.size());
            const auto copied = executor.execute_phase("mc30-inputs", tick_partition_count, [&](const std::size_t partition) {
                const auto range = partition_range(partition, moving.size());
                for (auto index = range.begin; index < range.end; ++index) script_inputs[index] = moving[index].state;
            });
            if (!copied) return core::Result<void>::failure(copied.error());
        }
        const auto& craft_squadron = craft_prep_.value().craft_squadron.value();
        const auto& collection = targets_.value().collection.value();
        const auto serviced_abilities = executor.execute_phase("abilities", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, moving.size());
            for (auto index = range.begin; index < range.end; ++index) {
                bool speed = moving[index].engines_recovered;
                if (rate_closes && moving[index].durability) {
                    auto& health = *moving[index].durability;
                    close_rate_window(health);
                    // WTA-30: an attacker that left the battle is forgotten, the others fade.
                    if (!health.attackers.empty()) {
                        std::erase_if(health.attackers, [&](const AttackerDamage& entry) {
                            return live_unit(moving, entry.attacker) == nullptr;
                        });
                        if (const auto* profile = impl_->health_profile(moving[index]); profile && impl_->durability.damage)
                            decay_attackers(*profile, impl_->durability.damage->attacker_decay.value_or(math::Fixed{}), health);
                    }
                }
                if (moving[index].abilities) {
                    const auto& profile = *impl_->abilities.find(moving[index].state.type_id);
                    const auto jammer = ability_slot(profile, AbilityKind::sensor_jamming);
                    const bool active = jammer && moving[index].abilities->slots[*jammer].active;
                    const auto lure = ability_slot(profile, AbilityKind::lure);
                    const bool luring = lure && moving[index].abilities->slots[*lure].active;
                    speed = impl_->service_abilities(moving[index], tick, plan_signals[index]) || speed;
                    lure_ended[index] = luring && !moving[index].abilities->slots[*lure].active ? 1U : 0U;
                    impl_->detect_stealth(moving[index], moving, tick); // WST-08
                    jammer_ended[index] = active && !moving[index].abilities->slots[*jammer].active ? 1U : 0U;
                    const auto self_destruct = ability_slot(profile, AbilityKind::self_destruct);
                    const bool was_destructing = self_destruct && moving[index].abilities->slots[*self_destruct].active;
                    detonating[index] = impl_->service_self_destruct(moving, index, craft_squadron, collection, tick) ? 1U : 0U;
                    self_destruct_stops[index] = self_destruct && !was_destructing
                        && moving[index].abilities->slots[*self_destruct].active
                        && profile.abilities[*self_destruct].stop_when_activated ? 1U : 0U;
                    mc30_fired[index] = impl_->service_mc30(moving[index], script_inputs, craft_squadron, collection, tick) ? 1U : 0U;
                }
                if (moving[index].ion_stun) Impl::service_ion_stun(moving[index], tick);
                auto& recipient = moving[index];
                if (recipient.corrupt) {
                    // WHE-34: drain before the final decrement, also on the last service. Emptying the shield starts the
                    // depletion effect (DG-08) and ends DEFEND (AB-17); a shield that is already empty is skipped.
                    if (recipient.durability && recipient.durability->shields.raw() > 0) {
                        auto& state = *recipient.durability;
                        const auto drain = recipient.corrupt->drain_per_frame;
                        const auto* profile = impl_->health_profile(recipient);
                        if (profile && impl_->durability.damage) {
                            lower_shields(*profile, *impl_->durability.damage, state, drain, tick);
                            impl_->end_depleted_defend(recipient, tick);
                        } else {
                            state.shields = math::Fixed::from_raw(std::max<std::int64_t>(0, state.shields.raw() - drain.raw()));
                        }
                    }
                    if (tick >= recipient.corrupt->expires_tick) {
                        recipient.corrupt.reset();
                        if (recipient.abilities) {
                            const auto& profile = *impl_->abilities.find(recipient.state.type_id);
                            for (std::size_t slot = 0; slot < profile.abilities.size(); ++slot) {
                                auto& state = recipient.abilities->slots[slot];
                                const auto& ability = profile.abilities[slot];
                                // Expiration countdowns are not already-recharged timers.
                                if ((!state.active || state.expires_tick == 0) && state.ready_tick <= tick
                                    && ability.recharge_frames > 0) state.ready_tick = tick + ability.recharge_frames;
                            }
                        }
                    }
                }
                if (!instant_recharge_.empty()) Impl::instant_recharge(moving[index], instant_recharge_, tick);
                speed_changed[index] = speed ? 1U : 0U;
            }
        });
        if (!serviced_abilities) {
            return core::Result<void>::failure(serviced_abilities.error());
        }
        // WAB-34: the signals in unit order. A craft signals through its team container, and the craft of one squadron
        // switch together, so their equal signals are one event.
        std::vector<Event> signals;
        for (const auto& produced : plan_signals) {
            for (auto event : produced) {
                if (const auto team = craft_squadron.find(event.unit); team != craft_squadron.end()) event.unit = team->second;
                // A unit that leaves a nebula on the tick its recharge ends has its ready signal already (WHZ-24).
                const auto& sent = *impacts_->events;
                if (std::find(sent.begin(), sent.end(), event) != sent.end()) continue;
                signals.push_back(event);
            }
        }
        std::sort(signals.begin(), signals.end(), [](const Event& left, const Event& right) {
            return std::tie(left.unit, left.sequence, left.kind) < std::tie(right.unit, right.sequence, right.kind);
        });
        signals.erase(std::unique(signals.begin(), signals.end()), signals.end());
        impacts_->events->insert(impacts_->events->end(), signals.begin(), signals.end());
        for (std::size_t index = 0; index < moving.size(); ++index) {
            auto& unit = moving[index];
            if (self_destruct_stops[index]) {
                unit.formation.reset();
                unit.state.order = order_for(StopPayload{}, tick);
                if (auto stopped = impl_->plan_order(unit, StopPayload{}, tick + 1); !stopped) return stopped;
            }
            // FD-47: ordered projectile IDs in this same admitted turn, after ordinary
            // ability service and before subsequent phase readers. No queued command.
            if (mc30_fired[index]) {
                const auto& profile = *impl_->abilities.find(unit.state.type_id);
                const auto slot = *ability_slot(profile, AbilityKind::cluster_bomb);
                if (profile.abilities[slot].spawned)
                    spawn_instant_ability(unit, AbilityKind::cluster_bomb, *profile.abilities[slot].spawned, unit.state.position);
            }
            if (jammer_ended[index]) register_jammer(unit.state.entity_id, false);
            if (detonating[index] != 0U) self_destructs.push_back(unit.state.entity_id);
            if (lure_ended[index] != 0U) lure_ends.push_back(unit.state.entity_id);
            if (speed_changed[index] != 0U && unit.motion && unit.motion->kind == MotionKind::path && !unit.formation) {
                replans.push_back(unit.state.entity_id);
            }
        }
    }
    impl_->concentrate_changed_targets.clear();
    if (auto serviced = impl_->service_concentrate(moving, tick, executor); !serviced) return serviced;
    if (auto serviced = impl_->service_beams(moving, tick, executor); !serviced) return serviced;
    if (auto serviced = impl_->service_weaken(moving, tick, executor); !serviced) return serviced;
    impl_->service_combat_mods(moving, tick);
    if (auto refreshed = impl_->refresh_concentrate_bonuses(moving, impl_->command_ledger, impl_->ledgers, executor); !refreshed) return refreshed;
    replans.insert(replans.end(), impl_->beam_replans.begin(), impl_->beam_replans.end());
    // WR-91: a retreat started or ended last tick, so the pursuit speed factor appeared or went away: the moving ships whose owner
    // carries one plan their path again at the new maximum speed (like AB-24's ability speed change; a formation keeps its leg).
    if (pending_retreat_.speed_replan) {
        pending_retreat_.speed_replan = false;
        for (const auto& unit : moving) {
            if (unit.motion && unit.motion->kind == MotionKind::path && !unit.formation
                && impl_->retreat_pursue_configured(unit.state.owner) && !impl_->retreat_holds(unit.state.entity_id))
                replans.push_back(unit.state.entity_id);
        }
    }
    for (const auto id : impl_->concentrate_changed_targets) {
        const auto unit = std::lower_bound(moving.begin(), moving.end(), id,
            [](const auto& value, const EntityId entity) { return value.state.entity_id < entity; });
        if (unit != moving.end() && unit->state.entity_id == id && unit->motion && unit->motion->kind == MotionKind::path) {
            unit->formation.reset();
            replans.push_back(id);
        }
    }
    // #3644: the object turn follows the ability service and the special-ability handlers and precedes the
    // replan merge, tracking, late impacts and the commands. Without a provider or recorded uses it is a no-op.
    if (auto turned = object_turn_seam(); !turned) return turned;
    std::sort(replans.begin(), replans.end());
    replans.erase(std::unique(replans.begin(), replans.end()), replans.end());
    // Tracking phase (#71, AV-02, AV-03): with avoidance rules and a move due this tick,
    // workers sample each tracked moving unit's prediction at the window boundaries of its
    // layer, from the layer's rolled anchor and from this frame, into disjoint slots. The
    // planning below stays serial in command order (AV-15).
    const auto& table = impl_->motion;
    const auto& frame = tracked_.value().frame.emplace(tick + 1);
    tracked_.value().rebuilt.emplace();
    auto& tracking = tracked_.value().tracking.emplace();
    auto& members_before = tracked_.value().members_before.emplace();
    if (table.avoidance) {
        members_before = layer_members(table, moving);
        // A speed change replans a move (AB-24): a due ability command may cause one.
        // HCB-59/FD-64: retained next legs need the same avoidance world as player moves.
        // SAE-10: a pending search tracks ships as its Reinforce below; the recording of a failed one keeps only its tick.
        bool moves_due = !replans.empty() || !orders_->waypoint_ready.empty() || impl_->searched_tick(tick) != nullptr;
        for (auto iterator = impl_->pending.begin(); iterator != impl_->pending.end() && iterator->first.tick == tick;
             ++iterator) {
            const auto& payload = iterator->second.payload;
            moves_due = moves_due || point_move(payload).has_value() || approach_target_of(payload) != invalid_entity_id
                || std::holds_alternative<AbilityPayload>(payload) || std::holds_alternative<AreaAbilityPayload>(payload)
                || std::holds_alternative<ReinforcePayload>(payload);
        }
        for (const auto& unit : moving) {
            moves_due = moves_due || (unit.formation && unit.formation->frame <= frame);
        }
        moves_due = moves_due || !approaches.empty();
        if (moves_due) {
            tracking.emplace();
            tracking->frame = frame;
            tracking->interval = table.avoidance->tracking_interval;
            tracking->windows = table.avoidance->tracking_windows;
            for (const auto& [id, arrival] : arrivals) {
                static_cast<void>(arrival);
                tracking->suspended.insert(id);
            }
            for (std::size_t index = 0; index < 4; ++index) {
                tracking->current_start[index] = rolled_start(impl_->tracking_anchor[index], frame, tracking->interval);
            }
            std::vector<TrackSamples> sampled(moving.size());
            std::vector<std::optional<core::Diagnostic>> sample_errors(moving.size());
            // PC-09: the plans of sliced searches that have ended, by unit, while the unit waits for them.
            std::vector<const Impl::SlicedSearch*> published(moving.size());
            for (std::size_t index = 0; index < moving.size(); ++index) {
                published[index] = published_search(*impl_, moving[index]);
            }
            const auto tracked = executor.execute_phase("tracking", tick_partition_count, [&](const std::size_t partition) {
                const auto range = partition_range(partition, moving.size());
                for (auto index = range.begin; index < range.end; ++index) {
                    const auto& unit = moving[index];
                    const auto* footprint = held_footprint(table, unit.state.type_id);
                    const bool moves = unit.motion && unit.motion->kind != MotionKind::none;
                    if (footprint == nullptr || footprint->obstacle || (!moves && published[index] == nullptr)) {
                        continue;
                    }
                    const auto layer = dynamic_layer_index(footprint->layer);
                    if (!layer) continue;
                    const auto fail = [&](const core::Diagnostic& error) {
                        sample_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure, "tick "
                            + std::to_string(tick) + " unit " + std::to_string(unit.state.entity_id) + ": " + error.message);
                    };
                    const auto yaw = yaw_degrees(unit.state.rotation);
                    if (!yaw) {
                        fail(yaw.error());
                        continue;
                    }
                    const auto start = tracking->current_start[*layer];
                    const auto sample = [&](const std::uint64_t from) {
                        return sample_tracking(unit, published[index], yaw.value(), from, tracking->interval, tracking->windows);
                    };
                    auto current = sample(start);
                    if (!current) {
                        fail(current.error());
                        continue;
                    }
                    sampled[index].current = std::move(current).value();
                    if (start != frame) {
                        auto fresh = sample(frame);
                        if (!fresh) {
                            fail(fresh.error());
                            continue;
                        }
                        sampled[index].fresh = std::move(fresh).value();
                    }
                }
            });
            if (!tracked) {
                return core::Result<void>::failure(tracked.error());
            }
            for (std::size_t index = 0; index < moving.size(); ++index) {
                if (sample_errors[index]) {
                    return core::Result<void>::failure(std::move(*sample_errors[index]));
                }
                if (!sampled[index].current.empty()) {
                    tracking->samples.emplace(moving[index].state.entity_id, std::move(sampled[index]));
                }
            }
        }
    }

    // WHE-63: turn births are already allocated and attached in command order.
    // Join only after the index-aligned movement/tracking inputs have finished.
    const auto first_turn_birth = object_turn_births_.empty() ? staging_->next_id.value() : object_turn_births_.front().state.entity_id;
    for (auto& born : object_turn_births_) {
        track_victory_change(nullptr, &born.state, false);
        moving.push_back(std::move(born));
    }
    object_turn_births_.clear();
    auto& production_census_visits = tracked_.value().production_census_visits.emplace(0);
    const bool buying = std::any_of(impl_->pending.begin(), impl_->pending.end(), [&](const auto& entry) {
        const auto* buy = std::get_if<BuyPayload>(&entry.second.payload);
        if (entry.first.tick != tick || buy == nullptr) return false;
        for (const auto& menu : impl_->economy.menus) {
            const auto* option = menu.find(buy->type);
            if (option != nullptr && (option->requirements.current_player || option->requirements.current_allies
                || !option->requirements.prerequisites.empty())) return true;
        }
        return false;
    });
    if (buying) {
        const auto counted = impl_->count_owned(moving, executor);
        if (!counted) return core::Result<void>::failure(counted.error());
        count_destruction_birth_ownership();
        production_census_visits += moving.size();
    }
    mark("staged_map_build", true);
    tracked_.value().staged.emplace(std::move(moving));
    sync_radar_creations(*tracked_->staged, first_turn_birth, *staging_->next_id);

    mark("staged_map_build", false);
    // Serial, in ascending projectile ID: each hit applies to the staged unit it reached (DG-01 to
    // DG-11). A unit killed by an earlier hit leaves at once; a later projectile that reached it
    // is spent without effect.
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::commands() {
    auto& arrivals = staging_.value().arrivals.value();
    auto& staged = tracked_.value().staged.value();
    auto& events = impacts_.value().events.value();
    const auto staged_unit = [&staged](const EntityId id) -> LiveUnit* {
        const auto found = staged.find(id);
        return found == staged.end() ? nullptr : &found->second;
    };
    PlanLanes lanes{*this};
    auto& concentrate_batches = lanes.concentrate_batches;
    auto& concentrate_new_bodies = lanes.concentrate_new_bodies;
    auto& concentrate_command_key = lanes.concentrate_command_key;
    auto concentrate_origin = impl_->setup.controllers ? CommandOrigin::engine : CommandOrigin::ordinary;
    SeatId concentrate_seat{};
    auto& waypoint_legs = lanes.waypoint_legs;
    auto& autofire_commands = lanes.autofire_commands;
    auto& autofire_switched = lanes.autofire_switched;
    auto& pending = lanes.pending;
    const auto submit = [&](const EntityId id, const LiveUnit& live, const std::size_t layer, const std::optional<std::uint64_t> clip) { return lanes.submit(id, live, layer, clip); };
    const auto world_for = [&](const std::size_t layer, CollisionWorld& world) { return lanes.world_for(layer, world); };
    const auto unit_failure = [&](const EntityId id, const core::Diagnostic& error) { return lanes.unit_failure(id, error); };
    const auto plan_pending = [&]() { return lanes.plan_pending(); };
    const auto plan_approach = [&](const EntityId id, LiveUnit& live, const Impl::ApproachPlan& plan) { return lanes.plan_approach(id, live, plan); };
    const auto replan = [&](const EntityId id) { return lanes.replan(id); };
    if (auto prepared = lanes.prepare_paths(); !prepared) return prepared;

    // Borrow callbacks from the phase-local lane scheduler.
    const CommandHandlers handlers{*this, std::cref(replan), std::cref(submit),
        std::cref(plan_approach), std::cref(world_for), concentrate_batches,
        concentrate_new_bodies, concentrate_command_key};
    const auto apply_ability = [&](const EntityId id, const AbilityPayload& payload) {
        return handlers.apply_ability(id, payload);
    };

    if (auto prepared = lanes.prepare_commands(); !prepared) return prepared;
    // TL-14, WR-37: an arrival shows its model at its show frame, and a script Hide(true) hides that same model, so the show
    // clears the script hide (a ship a script hid and then sent in with Cinematic_Hyperspace_In appears when it arrives).
    // Before this tick's commands: a Hide(true) issued in the show frame itself stays. Serial over the few arriving units,
    // ascending ID.
    for (const auto& [id, arrival] : arrivals) {
        if (arrival.frame != arrival_shown_frame(arrival)) continue;
        const auto found = staged.find(id);
        if (found != staged.end()) clear_script_hide(found->second);
    }
    // ADR-020: rare human gifts build this index lazily, including non-flying members.
    // No allocation/traversal, retained state or rollback work on idle/disabled ticks.
    struct GiftIndex {
        std::size_t arrivals_indexed{};
        std::map<EntityId, EntityId> members;
        std::map<EntityId, std::size_t> arrivals;
    };
    std::optional<GiftIndex> gift_index;
    auto& diagnostics = commands_->diagnostics.value();
    auto& searches = commands_->searches;
    // WAB-36: one authored-order holder pass through ordinary command admission. Immutable
    // candidate preparation is partitioned; command transactions commit in ascending holder ID.
    // The command-stage seam uses the persisted attack target, as the former split passes did.
    // Only an actual switch-on consumes the pass: a rejection or WHE-24 empty-query release
    // leaves the following candidate available. Both the queue and success set die this tick.

    // Borrow the lane and ability callbacks; their storage stays in this serial phase.
    const auto pending_empty = [&] { return pending.empty(); };
    const CommandOrders command_orders{*this, std::cref(apply_ability), std::cref(submit),
        std::cref(world_for), std::cref(plan_approach), std::cref(plan_pending),
        std::cref(pending_empty), std::cref(unit_failure)};
    bool autofire_queued = false;
    // A script reference (script_creation_namespace bit) names the object a direct creation made in this or an earlier
    // tick; it is swapped for that object's ID before the command runs. A reference with no live object stays as it
    // is and is skipped like any unknown unit. Creations only add references, so the index is extended, never rebuilt.
    std::map<std::uint64_t, EntityId> script_references;
    EntityId script_references_for = invalid_entity_id;
    const auto resolve_reference = [&](const EntityId id) -> EntityId {
        if ((id & script_creation_namespace) == 0) return id;
        if (script_references_for != staging_->next_id.value()) {
            script_references.clear();
            for (const auto& [unit_id, unit] : staged)
                if (unit.script_view && unit.script_view->identity != 0) script_references.emplace(unit.script_view->identity, unit_id);
            script_references_for = staging_->next_id.value();
        }
        const auto found = script_references.find(id);
        return found == script_references.end() ? id : found->second;
    };
    // One object leaves with no death (the shared tail of both removals below); false when it is dead or unknown. Whatever it
    // carries (its passengers) leaves with it, being part of its state.
    std::optional<bool> departing; // set while a Hyperspace_Away removes its objects: whether they keep their galactic link (TL-22)
    const auto erase_silently = [&](const EntityId id) {
        const auto found = staged.find(id);
        if (found == staged.end()) return false;
        const UnitState removed = found->second.state;
        impl_->adjust_owned(removed, false);
        track_victory_change(&removed, nullptr, false);
        despawned_.insert(id);
        if (departing) {
            departed_.emplace(id, *departing);
            // TL-22: the passengers share the fate of what carries them.
            const auto riders = [&](auto&& self, const std::vector<CarriedObject>& carried) -> void {
                for (const auto& rider : carried) {
                    despawned_.insert(rider.entity_id);
                    departed_.emplace(rider.entity_id, *departing);
                    self(self, rider.members);
                }
            };
            riders(riders, removed.contained);
        }
        staged.erase(found);
        return true;
    };
    // Object.Despawn() (TL-04) and the console's `removeunit` / `Victory`: every object goes, as one object. A squadron
    // container leaves with all its craft, a loaded carrier with its passengers (see erase_silently), and a squadron whose
    // last craft goes takes its container.
    const auto remove_whole = [&](const EntityId id) {
        const auto row = std::find_if(impl_->squadrons.begin(), impl_->squadrons.end(), [&](const auto& entry) {
            return entry.container == id || std::find(entry.members.begin(), entry.members.end(), id) != entry.members.end();
        });
        if (row == impl_->squadrons.end()) return erase_silently(id);
        bool removed = false;
        if (row->container == id) for (const auto member : row->members) removed = erase_silently(member) || removed;
        removed = erase_silently(id) || removed;
        if (row->container != id && std::none_of(row->members.begin(), row->members.end(), [&](const EntityId member) { return staged.find(member) != staged.end(); }))
            erase_silently(row->container);
        return removed;
    };
    // TL-22: a departing unit whose flight is over leaves the battle before this tick's commands.
    for (auto entry = staging_->departures.begin(); entry != staging_->departures.end();) {
        if (entry->second.frames_left != 0) { ++entry; continue; }
        const auto id = entry->first;
        departing = entry->second.keep_link;
        entry = staging_->departures.erase(entry);
        static_cast<void>(remove_whole(id));
        departing.reset();
    }
    auto& due_end = commands_.value().due_end.emplace(impl_->pending.begin());
    const auto placed = impl_->setup.story ? placed_order(impl_->pending, tick) : std::vector<const PlayerCommand*>{};
    std::size_t placed_next = 0;
    const auto commands_left = [&] {
        return (waypoint_legs && !waypoint_legs->empty()) || !concentrate_batches.empty() || !autofire_commands.empty()
            || (due_end != impl_->pending.end() && due_end->first.tick == tick);
    };
    while (true) {
        if (!commands_left()) {
            if (autofire_queued) break;
            autofire_queued = true;
            if (auto queued = lanes.queue_targeted_autofire(); !queued) return queued;
            if (!commands_left()) break;
        }
        PlayerCommand current;
        const bool waypoint_resume = (waypoint_legs && !waypoint_legs->empty());
        const bool engine_command = waypoint_resume || (concentrate_batches.empty() && !autofire_commands.empty());
        if (waypoint_resume) {
            current = std::move(waypoint_legs->front());
            waypoint_legs->pop_front();
        } else if (!concentrate_batches.empty()) {
            current = std::move(concentrate_batches.front());
            concentrate_batches.pop_front();
            current.origin = concentrate_origin;
            current.issuing_seat = concentrate_seat;
        } else if (!autofire_commands.empty()) {
            current = std::move(autofire_commands.front());
            autofire_commands.pop_front();
            if (autofire_switched.contains(current.units.front())) continue;
        } else {
            current = placed.empty() ? due_end->second : *placed[placed_next++];
            ++due_end; // it counts the tick's commands; at the last one it stands behind them all in either order
        }
        if (engine_command && impl_->setup.controllers) {
            current.origin = CommandOrigin::engine;
            current.issuing_seat = {};
        }
        // WAB-36: a synthesised command and the batch it recruits announce no order events.
        const bool silent = waypoint_resume || synthesised_command(current.key);
        // HCB-59: append once per existing coordinator, including unselected members.
        // This is command admission, outside partitioned per-entity tick services.
        if (!waypoint_resume) {
            if (const auto* move = std::get_if<MovePayload>(&current.payload); move && move->append) {
                const auto& membership = craft_prep_->craft_squadron.value();
                std::vector<EntityId> holders;
                for (const auto id : current.units) {
                    const auto member = membership.find(id);
                    const auto holder = member == membership.end() ? id : member->second;
                    if (std::find(holders.begin(), holders.end(), holder) == holders.end()) holders.push_back(holder);
                }
                current.units = std::move(holders);
            }
        }
        // TL-20: a poll names creations, not the objects they made.
        if (!std::holds_alternative<ScriptPollCreationsPayload>(current.payload))
            for (auto& unit_id : current.units) unit_id = resolve_reference(unit_id);
        if (auto* attack_target = std::get_if<AttackPayload>(&current.payload)) attack_target->target = resolve_reference(attack_target->target);
        if (auto* teleport_target = std::get_if<ScriptTeleportPayload>(&current.payload)) teleport_target->target = resolve_reference(teleport_target->target);
        const auto selected_units = current.units;
        if (!waypoint_resume) {
            if (const auto* move = std::get_if<MovePayload>(&current.payload); move && move->append) {
                std::set<CommandKey> coordinators;
                for (const auto id : selected_units) {
                    const auto found = staged.find(id);
                    if (found != staged.end() && found->second.state.owner == current.key.player_id
                        && session_detail::controller_admission(impl_->setup, current, found->second.state) == RejectReason::none
                        && found->second.waypoints && found->second.waypoints->coordinator)
                        coordinators.insert(*found->second.waypoints->coordinator);
                }
                for (const auto& [id, member] : staged) {
                    if (member.state.owner == current.key.player_id
                        && session_detail::controller_admission(impl_->setup, current, member.state) == RejectReason::none && member.waypoints
                        && member.waypoints->coordinator && coordinators.contains(*member.waypoints->coordinator)
                        && std::find(current.units.begin(), current.units.end(), id) == current.units.end())
                        current.units.push_back(id);
                }
            }
        }
        std::optional<PlayerCommand> resolved;
        const auto search = std::lower_bound(searches.begin(), searches.end(), current.key,
            [](const Commands::Search& entry, const CommandKey& key) { return entry.key < key; });
        if (search != searches.end() && search->key == current.key) {
            // SAE-10: a failed ring advances the live search without issuing a placement.
            if (!search->result.valid) continue;
            resolved = current;
            std::get<ReinforcePayload>(resolved->payload).position = search->result.position;
        }
        const auto& command = resolved ? *resolved : current;
        core::tick_profile::Scope command_scope(
            std::holds_alternative<MovePayload>(command.payload) ? "serial.commands.move"
            : std::holds_alternative<AttackPayload>(command.payload) ? "serial.commands.attack"
            : std::holds_alternative<ReinforcePayload>(command.payload) ? "serial.commands.reinforce"
            : "serial.commands.other");
        concentrate_command_key = command.key;
        concentrate_origin = command.origin;
        concentrate_seat = command.issuing_seat;
        // A command other than a move may read or change what the queued searches read.
        if (!std::holds_alternative<MovePayload>(command.payload) && !pending.empty()) {
            if (auto failed = plan_pending()) return unit_failure(failed->first, failed->second);
        }
        const auto issuer = command.key.player_id;
        if (const auto* control = std::get_if<BattleControlPayload>(&command.payload)) {
            if (!controller_rollback_) controller_rollback_ = impl_->setup.controllers;
            if (auto applied = detail::apply_battle_control_policy(impl_->setup, command); !applied) return applied;
            // Departure is a rare command-boundary transaction, never an entity
            // service pass. Count only mobile roots; attached craft follow them.
            std::map<EntityId, EntityId> members;
            const auto index_group = [&](const auto& group) {
                for (const auto id : group.members) members.emplace(id, group.container);
            };
            for (const auto& group : impl_->squadrons) index_group(group);
            for (const auto& group : staging_->arrived_squadrons.value()) index_group(group);
            std::map<SeatId, std::size_t> counts;
            const auto mode = control->policy.factions.front().mode;
            const bool returning = std::any_of(control->policy.seats.begin(), control->policy.seats.end(),
                [&](const auto& row) { return row.seat == control->departed && row.active; });
            for (const auto& row : control->policy.seats)
                if (row.active && row.kind == (mode == FactionController::humans ? SeatKind::human : SeatKind::ai))
                    counts.emplace(row.seat, 0);
            if (counts.empty()) {
                if (mode == FactionController::passive) continue; // unavailable provider: preserve current, now inactive identities
                return core::Result<void>::failure(detail::diagnostic(
                    diagnostic_codes::invalid_command, "departure has no configured fallback seat"));
            }
            std::vector<EntityId> roots;
            for (const auto& [id, unit] : staged) {
                if (unit.state.owner != issuer || unit.state.control != UnitControl::mobile || members.contains(id)) continue;
                const auto present = counts.find(unit.state.controller_seat);
                if (present != counts.end()) ++present->second;
                else roots.push_back(id);
            }
            std::sort(roots.begin(), roots.end());
            std::map<EntityId, SeatId> assigned;
            for (const auto id : roots) {
                const auto recipient = std::min_element(counts.begin(), counts.end(), [](const auto& a, const auto& b) {
                    return a.second != b.second ? a.second < b.second : a.first < b.first;
                });
                assigned.emplace(id, recipient->first); ++recipient->second;
            }
            // A returning seat whose side a co-op mate kept gets a share again by the same balance of mobile root counts, run
            // the other way: the seat with the most roots (ties: lowest seat) gives its highest entity ID until the returned
            // seat is at most one behind. A side that the AI held was assigned to it whole above.
            if (returning && counts.size() > 1) {
                std::map<SeatId, std::set<EntityId>> held;
                for (const auto& [id, unit] : staged) {
                    if (unit.state.owner != issuer || unit.state.control != UnitControl::mobile || members.contains(id)) continue;
                    const auto moved = assigned.find(id);
                    held[moved != assigned.end() ? moved->second : unit.state.controller_seat].insert(id);
                }
                for (;;) {
                    auto donor = counts.begin();
                    for (auto row = counts.begin(); row != counts.end(); ++row)
                        if (held[row->first].size() > held[donor->first].size()) donor = row;
                    auto& from = held[donor->first];
                    auto& to = held[control->departed];
                    if (from.size() <= to.size() + 1) break;
                    const auto id = *from.rbegin();
                    from.erase(id); to.insert(id);
                    assigned[id] = control->departed;
                }
            }
            for (auto [id, unit] : staged) {
                const auto member = members.find(id);
                const auto found = assigned.find(member == members.end() ? id : member->second);
                if (found == assigned.end() || unit.state.owner != issuer || unit.state.control != UnitControl::mobile) continue;
                Event event{tick, EventKind::controller_changed, issuer, command.key.sequence, id, OrderKind::battle_control};
                event.previous_controller = unit.state.controller_seat; event.controller = found->second;
                unit.state.controller_seat = found->second; events.push_back(event);
            }
            continue;
        }
        if (impl_->setup.controllers && command.origin == CommandOrigin::seat) {
            const auto& seats = impl_->setup.controllers->seats;
            const auto seat = std::find_if(seats.begin(), seats.end(), [&](const auto& row) {
                return row.seat == command.issuing_seat && row.player == issuer && row.active;
            });
            if (seat == seats.end()) {
                events.push_back(Event{tick, EventKind::order_rejected, issuer, command.key.sequence,
                    invalid_entity_id, order_kind(command.payload), RejectReason::unit_not_controlled});
                continue;
            }
        }
        const bool departed = std::any_of(impl_->quits.begin(), impl_->quits.end(),
            [&](const PlayerQuit& quit) { return quit.player == issuer; });
        const bool quitting = std::holds_alternative<QuitPayload>(command.payload);
        const bool takeover = impl_->setup.departure_policy && !quitting
            && std::binary_search(impl_->basic_ai.begin(), impl_->basic_ai.end(), issuer);
        if ((departed && !takeover) || (quitting && std::any_of(pending_quits_.begin(), pending_quits_.end(),
                [&](const PlayerQuit& quit) { return quit.player == issuer; }))) {
            if (!silent) events.push_back(Event{tick, EventKind::order_rejected, issuer, command.key.sequence,
                invalid_entity_id, order_kind(command.payload), RejectReason::battle_decided});
            diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                command_context(command.key) + ": player has intentionally quit", {}, core::Severity::warning));
            continue;
        }
        if (quitting) {
            // WBF-48: notify in command order; deactivation/results processing is after end-frame.
            pending_quits_.push_back(PlayerQuit{issuer, tick});
            events.push_back(Event{tick, EventKind::player_quit, issuer, command.key.sequence});
            continue;
        }
        if (const auto* gift = std::get_if<GiftPayload>(&command.payload)) {
            // Admission and commit share the ordered staged world: a preceding gift changes
            // the authority of the very next command, including another gift.
            auto reason = RejectReason::none;
            if (!impl_->setup.controllers || command.origin != CommandOrigin::seat)
                reason = RejectReason::unit_not_controlled;
            if (reason == RejectReason::none) {
                const auto& seats = impl_->setup.controllers->seats;
                const auto find_seat = [&](const SeatId id) {
                    return std::lower_bound(seats.begin(), seats.end(), id,
                        [](const auto& row, const auto value) { return row.seat < value; });
                };
                const auto sender = find_seat(command.issuing_seat);
                const auto recipient = find_seat(gift->recipient);
                if (sender == seats.end() || sender->seat != command.issuing_seat || !sender->active
                    || sender->kind != SeatKind::human || sender->player != issuer)
                    reason = RejectReason::unit_not_controlled;
                else if (recipient == seats.end() || recipient->seat != gift->recipient || !recipient->active
                    || recipient->kind != SeatKind::human || recipient->player != issuer
                    || recipient->seat == sender->seat)
                    reason = RejectReason::gift_recipient_invalid;
            }
            std::set<EntityId> transfers;
            if (reason == RejectReason::none) {
                if (!gift_index) {
                    gift_index.emplace();
                    for (const auto& group : impl_->squadrons)
                        for (const auto member : group.members) gift_index->members[member] = group.container;
                }
                const auto& born = staging_->arrived_squadrons.value();
                while (gift_index->arrivals_indexed < born.size()) {
                    const auto index = gift_index->arrivals_indexed++;
                    const auto& group = born[index];
                    gift_index->arrivals[group.container] = index;
                    for (const auto id : group.members) gift_index->members[id] = group.container;
                }
                std::set<EntityId> roots;
                for (const auto id : command.units) {
                    if (staged.find(id) == staged.end()) { reason = RejectReason::unit_not_live; break; }
                    const auto membership = gift_index->members.find(id);
                    const auto root = membership != gift_index->members.end() ? membership->second : id;
                    if (!roots.insert(root).second) continue;
                    transfers.insert(root);
                    const auto arrival = gift_index->arrivals.find(root);
                    const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), root,
                        [](const auto& row, const EntityId value) { return row.container < value; });
                    const auto* members = arrival != gift_index->arrivals.end() ? &born[arrival->second].members
                        : group != impl_->squadrons.end() && group->container == root ? &group->members : nullptr;
                    if (members) for (const auto attached_id : *members)
                        if (staged.find(attached_id) != staged.end()) transfers.insert(attached_id);
                }
                if (reason == RejectReason::none) for (const auto id : transfers) {
                    const auto unit = staged.find(id);
                    if (unit == staged.end()) { reason = RejectReason::unit_not_live; break; }
                    if (unit->second.state.owner != issuer || unit->second.state.control != UnitControl::mobile
                        || session_detail::controller_admission(impl_->setup, command, unit->second.state) != RejectReason::none) {
                        reason = RejectReason::unit_not_controlled;
                        break;
                    }
                }
            }
            if (reason != RejectReason::none) {
                events.push_back(Event{tick, EventKind::order_rejected, issuer, command.key.sequence,
                    invalid_entity_id, OrderKind::gift, reason});
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    command_context(command.key) + ": gift rejected (" + std::string(to_string(reason)) + ")",
                    {}, core::Severity::warning));
                continue;
            }
            for (const auto id : transfers) {
                auto& state = staged.find(id)->second.state; // every lookup validated before any mutation
                Event event{tick, EventKind::controller_changed, issuer, command.key.sequence, id, OrderKind::gift};
                event.previous_controller = state.controller_seat;
                event.controller = gift->recipient;
                state.controller_seat = gift->recipient;
                events.push_back(event);
            }
            continue;
        }
        if (const auto* cinematic = std::get_if<RetreatCinematicPayload>(&command.payload)) {
            if (auto applied = lanes.apply_cinematic(command, cinematic, issuer); !applied) return applied;
            continue;
        }
        if (const auto* retreat = std::get_if<RetreatPayload>(&command.payload)) {
            if (auto applied = lanes.apply_retreat(command, retreat, issuer); !applied) return applied;
            continue;
        }
        if (const auto* tsw = std::get_if<TacticalSuperweaponPayload>(&command.payload)) {
            if (auto applied = tsw_command(command, *tsw, issuer); !applied) return applied;
            continue;
        }
        if (const auto* special = std::get_if<SpecialFirePayload>(&command.payload)) {
            if (auto applied = handlers.special_fire(command, *special, issuer); !applied) return applied;
            continue;
        }
        if (const auto* beacon = std::get_if<BeaconPayload>(&command.payload)) {
            if (auto applied = lanes.apply_beacon(command, beacon, issuer); !applied) return applied;
            continue;
        }
        if (const auto* story = std::get_if<ScriptStoryPayload>(&command.payload)) {
            // WST-45, WGS-18/32/130: only the runtime of a battle that carries a story issues these, in command order.
            if (!impl_->setup.story) {
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    command_context(command.key) + ": story command in a battle without a story", {}, core::Severity::warning));
                continue;
            }
            if (story->action == StoryCommand::switch_control) {
                if (!difficulty_rollback_) difficulty_rollback_.emplace(DifficultyRollback{impl_->durability.difficulty,
                    impl_->owner_profiles, impl_->economy.players, impl_->active_switches});
                if (auto applied = impl_->switch_difficulty(*story, &staged); !applied) return applied;
                continue;
            }
            if (story->action == StoryCommand::change_owner) {
                // WST-40: the units of the type that the commands before this one left in the battle, in identity order.
                std::vector<EntityId> units;
                for (const auto& [id, unit] : staged) {
                    if (units.size() == story->count) break;
                    if (unit.state.type_id == story->type) units.push_back(id);
                }
                if (auto applied = lanes.scripted_change_owner({story->player}, units); !applied) return applied;
                continue;
            }
            story_command(*story);
            continue;
        }
        if (const auto* stance = std::get_if<ScriptStancePayload>(&command.payload)) {
            if (!impl_->setup.story) { // TL-24: only a story battle keeps stance changes
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    command_context(command.key) + ": stance change in a battle without a story", {}, core::Severity::warning));
                continue;
            }
            stance_command(*stance);
            continue;
        }
        if (const auto* recharge = std::get_if<ScriptRechargePayload>(&command.payload)) {
            // TL-23: the ability's recharge starts now, at its authored length (nothing when that is zero) or lasting the
            // given frames. A dead or unknown unit, or one without that ability, is skipped silently.
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found == staged.end() || !found->second.abilities) continue;
                const auto* profile = impl_->abilities.find(found->second.state.type_id);
                const auto slot = profile ? ability_slot(*profile, recharge->ability) : std::nullopt;
                if (!slot) continue;
                const auto frames = recharge->authored ? profile->abilities[*slot].recharge_frames : recharge->frames;
                if (recharge->authored && frames == 0) continue;
                auto& state = found->second.abilities->slots[*slot];
                state.ready_tick = tick + frames;
                // WSPL-11: it also stops the burn timer, so a burning super laser ends at its next service.
                const auto* laser = recharge->ability == AbilityKind::super_laser
                    ? impl_->beam_profile(found->second, AbilityKind::super_laser) : nullptr;
                if (laser && state.active) {
                    const auto& special = found->second.abilities->special.slots[static_cast<std::size_t>(laser - profile->special.data())];
                    if (special.laser_fired && !special.laser_ending) state.expires_tick = tick;
                }
            }
            continue;
        }
        if (const auto* poll = std::get_if<ScriptPollCreationsPayload>(&command.payload)) {
            // TL-20: each listed creation still waiting takes one try a round, in list order, in the name it was made in; the
            // try announces no order event. An empty list is every creation the issuer has waiting. A creation that has
            // arrived ignores the poll. One the battle does not know, one another player made (a player that quit no longer
            // polls its own), or an empty list with none waiting is refused.
            const auto refuse = [&](const EntityId reference, const RejectReason reason, const std::string& what) {
                events.push_back(Event{tick, EventKind::order_rejected, issuer, command.key.sequence, reference,
                    OrderKind::script_poll_creations, reason});
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    command_context(command.key) + ": " + what, {}, core::Severity::warning));
            };
            auto& waiting = *staging_->pending_creations;
            const auto held = [&](const EntityId reference) {
                return std::find_if(waiting.begin(), waiting.end(),
                    [&](const PendingCreation& entry) { return entry.payload.identity == reference; });
            };
            std::vector<EntityId> polled;
            if (command.units.empty()) {
                for (const auto& entry : waiting) if (entry.issuer == issuer) polled.push_back(entry.payload.identity);
                if (polled.empty()) refuse(invalid_entity_id, RejectReason::unit_not_live, "the poll's issuer has no creation waiting");
            }
            for (const auto reference : command.units) {
                const auto entry = held(reference);
                if (entry == waiting.end()) {
                    if (resolve_reference(reference) == reference) refuse(reference, RejectReason::unit_not_live, "the polled creation is unknown");
                } else if (entry->issuer != issuer && std::none_of(impl_->quits.begin(), impl_->quits.end(),
                               [&](const PlayerQuit& quit) { return quit.player == entry->issuer; })) {
                    refuse(reference, RejectReason::unit_not_owned, "the polled creation is another player's");
                } else {
                    polled.push_back(reference);
                }
            }
            // A round in which no try gets anywhere leaves the next one the same, so the rest of them are skipped.
            bool moved = true;
            for (std::uint32_t round = 0; round < poll->rounds && moved; ++round) {
                moved = false;
                for (const auto reference : polled) {
                    const auto found = held(reference);
                    if (found == waiting.end()) continue;
                    const auto entry = *found;
                    const auto announced = events.size();
                    polled_creation_ = reference;
                    const auto tried = handlers.economy(PlayerCommand{{tick, entry.issuer, entry.sequence}, {}, entry.payload});
                    polled_creation_ = 0;
                    if (!tried) return tried;
                    events.resize(announced);
                    const auto left = held(reference);
                    moved = moved || left == waiting.end() || left->attempt != entry.attempt;
                }
            }
            continue;
        }
        // #530: a buy, cancel or reinforce acts on the issuer's economy.
        if (const auto* reveal = std::get_if<RevealAllPayload>(&command.payload)) {
            if (auto applied = lanes.apply_reveal(command, reveal, issuer); !applied) return applied;
            continue;
        }
        if (const auto* local = std::get_if<ScriptFogRevealPayload>(&command.payload)) {
            if (auto applied = lanes.apply_local_reveal(command, *local, issuer); !applied) return applied;
            continue;
        }
        if (const auto* repair = std::get_if<RepairHardpointPayload>(&command.payload)) {
            if (auto applied = handlers.repair_hardpoint(command, *repair, issuer); !applied) return applied;
            continue;
        }
        if (economy_command(command.payload)) {
            if (auto applied = handlers.economy(command); !applied) return applied;
            continue;
        }
        if (const auto* invulnerable = std::get_if<ScriptInvulnerablePayload>(&command.payload)) {
            // TL-03: boolean, idempotent, no expiry. A dead or unknown unit is skipped silently (the
            // retail wrapper does nothing for it); a squadron applies the flag to each live member.
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found != staged.end()) found->second.script_invulnerable = invulnerable->enabled;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* hold = std::get_if<ScriptHoldFirePayload>(&command.payload)) {
            // Prevent_All_Fire: boolean, idempotent, no expiry. A dead or unknown unit is skipped silently; a
            // squadron applies the flag to each live member (the retail wrapper walks the team).
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found != staged.end()) found->second.hold_fire = hold->enabled;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* suspend = std::get_if<ScriptSuspendLocomotorPayload>(&command.payload)) {
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found != staged.end()) found->second.suspended_locomotor = suspend->enabled;
            }
            continue;
        }
        if (const auto* garrison = std::get_if<ScriptGarrisonSpawnPayload>(&command.payload)) {
            // Lua Set_Garrison_Spawn(flag) (TL-07): the object's own garrison-spawn flag (FL-13), idempotent, no
            // expiry. A dead or unknown unit is skipped silently. Only the listed object changes, never its squadron.
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found != staged.end()) found->second.state.garrison_enabled = garrison->enabled;
            }
            continue;
        }
        if (const auto* change = std::get_if<ScriptChangeOwnerPayload>(&command.payload)) {
            if (auto applied = lanes.scripted_change_owner(*change, command.units); !applied) return applied;
            continue;
        }
        if (const auto* hide = std::get_if<ScriptHidePayload>(&command.payload)) {
            // Lua Hide(flag): boolean, idempotent, presentation only. A dead or unknown unit is skipped silently; a
            // squadron applies the flag to each live member (the retail wrapper hides the object's own model, and a
            // team's members are the objects that carry one).
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found == staged.end()) return;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.hidden = hide->hidden;
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* override_speed = std::get_if<ScriptMaxSpeedOverridePayload>(&command.payload)) {
            // Lua Override_Max_Speed (SMS-01): a number sets the listed unit's override, false clears it. A dead or unknown
            // unit is skipped silently. Only the listed unit changes (the original does not touch a team's members).
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found == staged.end()) continue;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.max_speed_override = override_speed->set ? std::optional(override_speed->speed) : std::nullopt;
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            }
            continue;
        }
        if (const auto* capture_disable = std::get_if<ScriptCaptureDisablePayload>(&command.payload)) {
            // Lua Disable_Capture (SCP-01): true adds one to the listed unit's disable counter, false takes one off, never
            // below zero. A dead or unknown unit is skipped silently.
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found == staged.end()) continue;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                if (capture_disable->disable) {
                    if (view.capture_disable_count != std::numeric_limits<std::uint32_t>::max()) ++view.capture_disable_count;
                } else if (view.capture_disable_count != 0) {
                    --view.capture_disable_count;
                }
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            }
            continue;
        }
        if (const auto* behavior = std::get_if<ScriptEnableBehaviorPayload>(&command.payload)) {
            // Lua Enable_Behavior (TL-29): only the listed object, only when its type has the behaviour. A dead or unknown
            // unit is skipped silently.
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found == staged.end() || !impl_->has_reveal_service(found->second.state.type_id)) continue;
                const auto arrival = arrivals.find(id);
                switch_reveal_service(found->second, behavior->enabled,
                    arrival != arrivals.end() && arrival->second.frame < arrival_reveal_frame);
            }
            continue;
        }
        if (const auto* targeting = std::get_if<ScriptTargetingSetPayload>(&command.payload)) {
            // Lua Set_Targeting_Priorities (WTA-21, EX-59): the listed unit and each live member of a squadron take the set as
            // a runtime override of the type's Targeting_Priority_Set. A dead or unknown unit is skipped silently, and so
            // is a set the combat table does not hold (the script host only issues indices it resolved from that table).
            if (targeting->set >= impl_->combat.priority_sets.size()) continue;
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found == staged.end()) return;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.targeting_set = targeting->set;
                found->second.script_view = view;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* unkillable = std::get_if<ScriptCannotBeKilledPayload>(&command.payload)) {
            // Lua Set_Cannot_Be_Killed(flag) (SCK-01): boolean, idempotent. A dead or unknown unit is skipped silently; the
            // flag lands on the listed unit and on each live member of a squadron (the original sets it on the team's
            // members first, then on the object itself).
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found == staged.end()) return;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.cannot_be_killed = unkillable->enabled;
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* opportunity = std::get_if<ScriptPreventOpportunityFirePayload>(&command.payload)) {
            // Lua Prevent_Opportunity_Fire(flag) (POF-01): the mark lands on the listed unit and on each live member of a
            // squadron (the original marks the team's members, then the object itself). Same group rules as Hide.
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found == staged.end()) return;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.opportunity_fire_prevented = opportunity->prevent;
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (std::holds_alternative<ScriptResetAbilityCounterPayload>(command.payload)) {
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found == staged.end() || !found->second.abilities) continue;
                end_recharges(*found->second.abilities, tick);
            }
            continue;
        }
        if (const auto* selectable = std::get_if<ScriptSelectablePayload>(&command.payload)) {
            // Lua Set_Selectable(flag): the unit refuses player selection while it is false. Same group rules as Hide.
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found == staged.end()) return;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.unselectable = !selectable->selectable;
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* prevent = std::get_if<ScriptPreventAiPayload>(&command.payload)) {
            // Lua Prevent_AI_Usage(flag) (TL-08): the AI's unit selection skips the unit while it is true. Same group rules as Hide.
            const auto apply = [&](const EntityId id) {
                const auto found = staged.find(id);
                if (found == staged.end()) return;
                auto view = found->second.script_view.value_or(ScriptViewState{});
                view.ai_excluded = prevent->excluded;
                found->second.script_view = view.any() ? std::optional(view) : std::nullopt;
            };
            const auto& born_squadrons = staging_->arrived_squadrons.value();
            for (const auto id : command.units) {
                // TL-20: a reference to a creation that is still waiting keeps the flag for its birth.
                if ((id & script_creation_namespace) != 0 && staging_->pending_creations) {
                    for (auto& entry : *staging_->pending_creations)
                        if (id >= entry.payload.identity && id - entry.payload.identity < script_reference_member_limit)
                            entry.ai_excluded = prevent->excluded;
                    continue;
                }
                apply(id);
                const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                    [](const auto& row, const EntityId value) { return row.container < value; });
                if (group != impl_->squadrons.end() && group->container == id)
                    for (const auto member : group->members) apply(member);
                for (const auto& arrival : born_squadrons)
                    if (arrival.container == id) for (const auto member : arrival.members) apply(member);
            }
            continue;
        }
        if (const auto* to_point = std::get_if<ScriptTeleportPositionPayload>(&command.payload)) {
            for (const auto id : command.units) {
                if (auto moved = lanes.scripted_teleport_position(*to_point, id); !moved) return moved;
            }
            continue;
        }
        if (const auto* face = std::get_if<ScriptFaceImmediatePayload>(&command.payload)) {
            for (const auto id : command.units) {
                const auto found = staged.find(id);
                if (found == staged.end()) continue;
                auto facing = tsw_facing(found->second.state.position, face->position);
                if (!facing) return core::Result<void>::failure(facing.error());
                // The original resets all facing angles to zero when both points coincide.
                found->second.state.rotation = facing.value().value_or(math::identity_quat());
                found->second.placement_cache.reset();
                found->second.banked_placement_cache.reset();
            }
            continue;
        }
        if (const auto* hyperspace = std::get_if<ScriptHyperspaceInPayload>(&command.payload)) {
            for (const auto id : command.units) {
                if (auto started = lanes.scripted_hyperspace_in(*hyperspace, id); !started) return started;
            }
            continue;
        }
        if (std::holds_alternative<ScriptCancelHyperspacePayload>(command.payload)) {
            for (const auto id : command.units) {
                if (auto cancelled = lanes.scripted_cancel_hyperspace(id); !cancelled) return cancelled;
            }
            continue;
        }
        if (const auto* teleport = std::get_if<ScriptTeleportPayload>(&command.payload)) {
            for (const auto id : command.units) {
                if (auto moved = lanes.scripted_teleport(*teleport, id); !moved) return moved;
            }
            continue;
        }
        if (const auto* detour = std::get_if<AttackDetourPayload>(&command.payload)) {
            for (const auto id : command.units) {
                if (auto diverted = lanes.attack_detour(*detour, id); !diverted) return diverted;
            }
            continue;
        }
        if (const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload)) {
            // The debug console's battle verbs (replay opcode 57, debug wrapper only, space battles). No unit list: this phase
            // picks its own targets in ascending unit id, so every peer and a replay pick the same ones whatever each can see.
            switch (cheat->kind) {
            // A flip (value 2) is the session's own state in command order: two presses in one tick are back where they began.
            case BattleCheatKind::objects_damaged: objects_off_ = cheat->value == battle_cheat_flip ? !objects_off_ : cheat->value == 0U; break;
            case BattleCheatKind::cease_fire: cease_fire_ = cheat->value == battle_cheat_flip ? !cease_fire_ : cheat->value != 0U; break;
            case BattleCheatKind::movement: {
                if (auto failed = plan_pending()) return unit_failure(failed->first, failed->second);
                const auto next = movement_change(impl_->movement_rules, impl_->initial_movement, *cheat);
                if (next && *next != impl_->movement_rules) {
                    impl_->apply_movement_rules(*next);
                    // Preserve predictions and in-flight searches. Rebuild only the
                    // geometry over the samples for the next order in this tick.
                    if (auto& tracking = tracked_.value().tracking.value())
                        for (auto& view : tracking->views) view.reset();
                }
                break;
            }
            case BattleCheatKind::remove_type: {
                // The first object whose ORIGINAL (purchase) type is the named one, any owner, a deployed variant included; one per
                // command, with its craft or passengers. Ids ascend, so the pick is the same on every peer.
                for (const auto& entry : staged) {
                    if (purchase_identity(entry.second.state) != cheat->type) continue;
                    remove_whole(entry.first);
                    break;
                }
                break;
            }
            case BattleCheatKind::complete:
                impl_->complete_builds(static_cast<PlayerId>(cheat->value), tick, staged_unit, staging_->ledgers.value());
                break;
            // The issuer's own switches are read off the executed commands, from the next tick on.
            case BattleCheatKind::instant_recharge:
            case BattleCheatKind::instant_build: break;
            case BattleCheatKind::heal: {
                // The named units, a squadron with its craft, in the command's order. No owner test, as for the console's `kill`.
                bool healed = false;
                const auto apply = [&](const EntityId id) {
                    if (auto* unit = staged_unit(id)) healed = heal_fully(*unit) || healed;
                };
                for (const auto id : command.units) {
                    apply(id);
                    const auto group = std::lower_bound(impl_->squadrons.begin(), impl_->squadrons.end(), id,
                        [](const auto& row, const EntityId value) { return row.container < value; });
                    if (group != impl_->squadrons.end() && group->container == id) for (const auto member : group->members) apply(member);
                    for (const auto& arrival : staging_->arrived_squadrons.value())
                        if (arrival.container == id) for (const auto member : arrival.members) apply(member);
                }
                if (healed) break;
                events.push_back(Event{tick, EventKind::order_rejected, issuer, command.key.sequence, command.units.front(),
                    OrderKind::battle_cheat, RejectReason::unit_not_live});
                diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                    command_context(command.key) + ": heal found no living unit with health", {}, core::Severity::warning));
                break;
            }
            // A credit grant acts on a ledger, so it runs with the economy commands above and never reaches this switch.
            case BattleCheatKind::grant_credits: break;
            case BattleCheatKind::victory:
            case BattleCheatKind::end_battle: {
                const auto winner = static_cast<PlayerId>(cheat->value);
                // A battle that has already ended keeps its result and its objects.
                if (pending_outcome_ && pending_outcome_->end_tick <= tick) break;
                if (cheat->kind == BattleCheatKind::victory) {
                    // Every object of a player hostile to the winner leaves silently (it counts no loss): squadrons with their craft
                    // and loaded carriers with their passengers included.
                    std::vector<EntityId> enemies;
                    for (const auto& entry : staged)
                        if (impl_->is_hostile_to(winner, entry.second.state.owner)) enemies.push_back(entry.first);
                    for (const auto id : enemies) static_cast<void>(remove_whole(id));
                }
                // The battle is decided for the winner now, replacing a countdown that was still running.
                const auto condition = impl_->victory.condition != VictoryCondition::none
                    ? impl_->victory.condition : VictoryCondition::all_enemy_units_destroyed;
                pending_outcome_ = BattleOutcome{condition, winner, impl_->teams.at(winner), tick, invalid_entity_id, tick};
                pending_victory_event_ = Event{tick, EventKind::victory, winner};
                break;
            }
            }
            continue;
        }
        if (std::holds_alternative<ScriptDespawnPayload>(command.payload)) {
            // #7886: Lua Object.Despawn(). The object leaves the battle in this frame's command phase, in ascending command
            // order like every other engine command: no destruction event, no kill record, no death effect, no score. A dead or
            // unknown unit is skipped silently. TL-04: a squadron container leaves with all its craft, a craft leaves alone (its
            // squadron goes with its last craft), and a carrier takes its passengers with it.
            // Every removed object leaves through the same survivor-keyed cleanup a destroyed unit gets later in this frame (hangar
            // spawner, pad and construction links, population share, income source, targets), and the victory census and the
            // star base list are updated here as a silent removal: it counts no loss and decides no battle.
            // TL-22: with `flight` the unit flies out first and leaves `departure_frames` later.
            const auto& despawn = std::get<ScriptDespawnPayload>(command.payload);
            if (despawn.flight) {
                for (const auto id : command.units)
                    if (auto sent = lanes.scripted_hyperspace_away(despawn, id); !sent) return sent;
                continue;
            }
            for (const auto id : command.units) static_cast<void>(remove_whole(id));
            continue;
        }
        const auto* damage = std::get_if<DamagePayload>(&command.payload);
        auto command_reason = RejectReason::none;
        bool attack_assignment_allowed = true;
        // The unit an attack, attack-move or guard sends its units towards (#452).
        const auto approach = approach_target_of(command.payload);
        if (const auto* attack = std::get_if<AttackPayload>(&command.payload)) {
            const auto target = staged.find(attack->target);
            if (target == staged.end()) {
                command_reason = RejectReason::target_not_live;
            } else if (!impl_->is_hostile_to(issuer, target->second.state.owner)) {
                command_reason = RejectReason::target_not_hostile;
            } else if (attack->hardpoint != attack_hull
                && !impl_->target_hardpoint_standing(target->second, attack->hardpoint)) {
                command_reason = RejectReason::hardpoint_invalid;
            }
            if (target != staged.end()) {
                // WCC-25: direct assignment promotes a craft to its team, then refuses an
                // invalid type without replacing the held target. The outer order still
                // proceeds; collision and special-weapon admission belong to scans only. A squadron
                // team holds such a target, but its members take it only through that admission
                // (session_step_targets.cpp, #3922).
                const auto& membership = craft_prep_.value().craft_squadron.value();
                const auto member = membership.find(attack->target);
                const auto container = member != membership.end() ? staged.find(member->second) : target;
                const auto* target_profile = impl_->combat.find(
                    container != staged.end() ? container->second.state.type_id : target->second.state.type_id);
                attack_assignment_allowed = target_profile == nullptr || target_profile->valid_target;
            }
        } else if (approach != invalid_entity_id && staged.find(approach) == staged.end()) {
            command_reason = RejectReason::target_not_live;
        }
        std::size_t rejected = 0;
        auto first_reason = RejectReason::none;
        // FM-01: the tracked ships a move command accepts, in command order; two or more move
        // as a group once every unit of the command is accepted.
        std::vector<EntityId> group;
        // FO-07 (#552): the squadrons the command sends flying to a point, in command order.
        std::vector<EntityId> squadron_group;
        // FM-28: the units that took the command's order, in command order.
        std::vector<EntityId> accepted;
        for (const auto unit_id : command.units) {
            auto reason = command_reason;
            const auto unit = staged.find(unit_id);
            const DurabilityProfile* profile = nullptr;
            if (reason == RejectReason::none) {
                if (unit == staged.end()) {
                    reason = RejectReason::unit_not_live;
                } else if (damage != nullptr) {
                    // Scripted damage (HD-30) may hit any live unit, whoever owns it.
                    profile = unit->second.durability ? impl_->health_profile(unit->second) : nullptr;
                    if (profile == nullptr) {
                        reason = RejectReason::not_damageable;
                    } else if (!damage_target_valid(*profile, damage->hardpoint)) {
                        reason = RejectReason::hardpoint_invalid;
                    }
                } else if (unit->second.state.owner != issuer) {
                    reason = RejectReason::unit_not_owned;
                } else if (const auto control = session_detail::controller_admission(impl_->setup, command, unit->second.state);
                    control != RejectReason::none) {
                    reason = control;
                } else if (arrivals.contains(unit_id) || staging_->departures.contains(unit_id)) {
                    reason = RejectReason::arriving; // #530 PU-39; TL-22: a departing unit takes no order either
                } else if (const auto* ability = std::get_if<AbilityPayload>(&command.payload)) {
                    auto applied = handlers.apply_ability(unit_id, *ability, command.issuing_seat);
                    if (!applied) {
                        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
                            command_context(command.key) + " unit " + std::to_string(unit_id) + ": "
                                + applied.error().message));
                    }
                    reason = applied.value();
                    // WSPL-10: an order holds its target; the autofire pass (WAB-36) only switches the ability on.
                    if (reason == RejectReason::none && !synthesised_command(command.key)
                        && ability->ability == AbilityKind::super_laser && ability->action == AbilityAction::activate)
                        impl_->hold_laser_target(unit->second, ability->target);
                    if (reason == RejectReason::none && synthesised_command(command.key)
                        && ability->action == AbilityAction::activate && unit->second.abilities) {
                        const auto* ability_profile = impl_->abilities.find(unit->second.state.type_id);
                        const auto slot = ability_profile ? ability_slot(*ability_profile, ability->ability) : std::nullopt;
                        if (slot && unit->second.abilities->slots[*slot].active) autofire_switched.insert(unit_id);
                    }
                } else if (const auto* area = std::get_if<AreaAbilityPayload>(&command.payload)) {
                    auto applied = handlers.apply_area_ability(unit_id, *area);
                    if (!applied) return core::Result<void>::failure(applied.error());
                    reason = applied.value();
                } else if (const auto* manual = std::get_if<ManualTargetPayload>(&command.payload)) {
                    auto applied = handlers.apply_manual_target(unit_id, *manual, issuer);
                    if (!applied) return core::Result<void>::failure(applied.error());
                    reason = applied.value();
                } else if (approach != invalid_entity_id && unit_id == approach) {
                    reason = RejectReason::target_is_unit;
                } else if (const auto* attack = std::get_if<AttackPayload>(&command.payload);
                    attack != nullptr && impl_->hidden_from(staged, attack->target, unit->second, tick)) {
                    reason = RejectReason::target_hidden; // WST-11
                }
            }
            Event event{
                .tick = tick,
                .kind = EventKind::order_accepted,
                .player = issuer,
                .sequence = command.key.sequence,
                .unit = unit_id,
                .order = order_kind(command.payload),
                .reason = reason,
                .hardpoint = 0,
            };
            if (reason != RejectReason::none) {
                event.kind = EventKind::order_rejected;
                if (rejected++ == 0) {
                    first_reason = reason;
                }
                if (!silent && std::find(selected_units.begin(), selected_units.end(), unit_id) != selected_units.end()) events.push_back(event);
                continue;
            }
            if (!silent && std::find(selected_units.begin(), selected_units.end(), unit_id) != selected_units.end()) events.push_back(event);
            // An ability command acted above; it never becomes the unit's order (AB-10).
            if (std::holds_alternative<AbilityPayload>(command.payload)
                || std::holds_alternative<AreaAbilityPayload>(command.payload)
                || std::holds_alternative<ManualTargetPayload>(command.payload)) continue;
            if (damage == nullptr) {
                if (auto applied = command_orders.apply(command, selected_units, unit_id, unit->second,
                    approach, waypoint_resume, attack_assignment_allowed, group, squadron_group); !applied) return applied;
                accepted.push_back(unit_id);
                continue;
            }
            if (auto applied = lanes.scripted_damage(command, damage, unit_id, profile); !applied) return applied;
        }
        // FM-28 (debug build, retail capture): an attack of a group that holds ships as well as squadrons first sends each
        // squadron to escort the group's ship nearest it (never the attack target); the squadron takes the attack once that
        // ship has stopped (the squadron movement step). A move is not held back: every unit flies to the point at once.
        bool with_ships = false;
        if (damage == nullptr && !accepted.empty() && craft_prep_ && craft_prep_->minds && craft_prep_->craft_squadron) {
            const auto* move = std::get_if<MovePayload>(&command.payload);
            const auto* attack = std::get_if<AttackPayload>(&command.payload);
            if (move != nullptr || (attack != nullptr && attack_assignment_allowed)) {
                auto& minds = craft_prep_->minds.value();
                const auto& membership = craft_prep_->craft_squadron.value();
                const auto team_of = [&](const EntityId id) {
                    const auto member = membership.find(id);
                    return member != membership.end() ? member->second : id;
                };
                const EntityId excluded = attack != nullptr ? team_of(attack->target) : invalid_entity_id;
                std::vector<EntityId> ships;
                for (const auto id : accepted) {
                    if (minds.find(id) != minds.end() || membership.find(id) != membership.end() || id == excluded) continue;
                    const auto ship = staged.find(id);
                    if (ship == staged.end() || impl_->motion.find(ship->second.state.type_id) == nullptr) continue;
                    const auto* footprint = tracked_footprint(impl_->motion, ship->second.state.type_id);
                    if (footprint != nullptr && dynamic_layer_index(footprint->layer)) ships.push_back(id);
                }
                with_ships = !ships.empty();
                if (attack != nullptr && with_ships) {
                    for (const auto id : accepted) {
                        const auto mind = minds.find(id);
                        const auto team = staged.find(id);
                        if (mind == minds.end() || team == staged.end()) continue;
                        // The nearest ship to the squadron, by exact squared 3D distance; command order on a tie.
                        EntityId escort = invalid_entity_id;
                        math::detail::UInt192 best{};
                        for (const auto ship_id : ships) {
                            const auto& a = team->second.state.position;
                            const auto& b = staged.at(ship_id).state.position;
                            math::detail::UInt192 total = math::detail::from_u64(0);
                            for (const auto& [p, q] : {std::pair{a.x, b.x}, std::pair{a.y, b.y}, std::pair{a.z, b.z}}) {
                                const auto magnitude = math::detail::unsigned_magnitude(p.raw() - q.raw());
                                static_cast<void>(math::detail::add_magnitude(total, math::detail::multiply_u64(magnitude, magnitude)));
                            }
                            if (escort == invalid_entity_id || math::detail::compare(total, best) < 0) { escort = ship_id; best = total; }
                        }
                        auto& state = minds.at(mind->first);
                        SquadronGroupOrder order;
                        order.attack = true;
                        order.target = excluded;
                        order.hardpoint = attack->hardpoint;
                        apply_squadron_order(state, GuardPayload{{}, escort}, team->second.state.position, impl_->motion.squadrons);
                        state.group_order = order;
                        std::erase(squadron_group, id);
                    }
                }
            }
        }
        if (!squadron_group.empty()) {
            // FM-28 (retail capture): squadrons moved together with ships fly steadily to their own places; they do not
            // pace each other on shared lanes.
            if (auto spread = lanes.spread_squadrons(squadron_group, !with_ships); !spread) {
                return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
                    command_context(command.key) + ": " + spread.error().message));
            }
        }
        if (!group.empty()) {
            const auto planned = lanes.plan_group(command, group);
            if (!planned) {
                return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
                    command_context(command.key) + ": " + planned.error().message));
            }
        }
        if (rejected != 0) {
            diagnostics.push_back(detail::diagnostic(diagnostic_codes::command_rejected,
                command_context(command.key) + ": " + std::to_string(rejected) + " of "
                    + std::to_string(command.units.size()) + " unit orders rejected (first: "
                    + std::string(to_string(first_reason)) + ")",
                {}, core::Severity::warning));
        }
    }

    // #13444: after the tick's own orders, so a build bought this tick finishes with it. A few players and their pads, no unit pass.
    for (const auto player : instant_build_) impl_->complete_builds(player, tick, staged_unit, staging_->ledgers.value());

    return lanes.finish();
}

void session_detail::Tick::pay_bounty(const TypeId victim, const PlayerId owner, const PlayerId killer) {
    // WGCH-65/164, WGP-189: sparse ordered final-blow accounting. Visit retained
    // modifier sources only; there is no new per-entity periodic service.
    const auto& rules = impl_->economy;
    if (!rules.bounty_collection_enabled || !killer || killer == owner || impl_->allied(owner, killer)) return;
    const auto value = std::lower_bound(rules.bounty_values.begin(), rules.bounty_values.end(), victim,
        [](const auto& row, TypeId id) { return row.first < id; });
    if (value == rules.bounty_values.end() || value->first != victim || value->second <= math::Fixed{}) return;
    const auto player = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(),
        [&](const auto& row) { return row.player_id == owner; });
    if (player == impl_->setup.players.end() || !impl_->teams.contains(killer)) return;
    auto& accounts = staging_->ledgers.value();
    const auto& live = tracked_->staged.value();
    for (auto& recipient : accounts) {
        if (!impl_->allied(recipient.player, killer)) continue;
        std::map<std::int32_t, math::Fixed> categories;
        for (const auto& account : accounts) for (const auto& held : account.completed) {
            const auto* profile = rules.upgrade(held.type);
            if (!profile || profile->bounties.empty()) continue;
            const auto source = live.find(held.station);
            if (source == live.end()) continue;
            // LR4-24, WPR-33: in a space skirmish the buyer holds the research even at an allied station.
            const auto holder = !impl_->setup.campaign && impl_->setup.domain == BattleDomain::space
                ? account.player : source->second.state.owner;
            for (const auto& bounty : profile->bounties) {
                if (recipient.player != holder
                    && (!bounty.all_allies || !impl_->allied(recipient.player, holder))) continue;
                if (!std::binary_search(bounty.factions.begin(), bounty.factions.end(), player->faction_id)) continue;
                auto& category = categories[bounty.category];
                category = std::max(category, bounty.percentage);
            }
        }
        math::Fixed percentage;
        for (const auto& [category, contribution] : categories) {
            (void)category;
            const auto sum = math::add(percentage, contribution);
            if (!sum) { bounty_error_ = sum.error(); return; }
            percentage = sum.value();
        }
        if (percentage <= math::Fixed{}) continue;
        const auto scaled = math::multiply(value->second, percentage);
        if (!scaled) { bounty_error_ = scaled.error(); return; }
        auto integral = scaled.value().trunc_to_integer();
        if (scaled.value().raw() % math::Fixed::scale >= math::Fixed::scale / 2) ++integral;
        const auto payment = math::Fixed::from_integer(std::max<std::int64_t>(1, integral));
        if (!payment) { bounty_error_ = payment.error(); return; }
        const auto policy = rules.player_at(recipient.player, tick);
        if (!policy) continue;
        auto paid = change_credits(recipient, *policy, payment.value());
        if (!paid) { bounty_error_ = paid.error(); return; }
        const auto tally = math::add(recipient.collected_bounty, payment.value());
        if (!tally) { bounty_error_ = tally.error(); return; }
        recipient.collected_bounty = tally.value();
    }
}

Event session_detail::Tick::destruction_event(const std::uint64_t event_tick, const EventKind kind, const UnitState& unit,
    const std::uint32_t hardpoint, const PlayerId killer, const bool killed) {
    if (const auto* health = impl_->durability.find(unit.type_id)) {
        if (kind == EventKind::hardpoint_destroyed && hardpoint < health->hardpoints.size())
            set_named_hardpoint_gate(unit, health->hardpoints[hardpoint].special_ability_name, false);
        else if (kind == EventKind::unit_destroyed)
            for (const auto& point : health->hardpoints)
                if (!point.special_ability_name.empty()) set_named_hardpoint_gate(unit, point.special_ability_name, false);
        const bool affects_gate = kind == EventKind::hardpoint_destroyed
            ? hardpoint < health->hardpoints.size() && health->hardpoints[hardpoint].allows_special_weapon_use
            : kind == EventKind::unit_destroyed && std::any_of(health->hardpoints.begin(), health->hardpoints.end(),
                [](const HardpointProfile& entry) { return entry.allows_special_weapon_use; });
        if (affects_gate) set_special_hardpoint_gate(unit.owner, false);
    }
    if (kind == EventKind::unit_destroyed) {
        if (impl_->setup.domain == BattleDomain::space && !loss_ids_.contains(unit.entity_id)
            && !destruction_birth_error_) {
            if (auto born = create_destruction_survivors(unit); !born) destruction_birth_error_ = born.error();
        }
        // WHE-41/50: sparse ordered destruction, members before their contained team.
        // These limbo identities were never admitted to the victory or spatial census.
        const auto destroy_rider = [&](auto&& self, const CarriedObject& rider) -> void {
            // G-09: a land garrison host that is not off the ground releases its occupants; the garrison service places them.
            if (impl_->land) if (const auto* hiding = impl_->land->garrison_hiding(rider.entity_id); hiding && !impl_->land->garrison_dies_with_host(*hiding)) return;
            for (const auto& member : rider.members) self(self, member);
            if (!loss_ids_.insert(rider.entity_id).second) return;
            pay_bounty(rider.type_id, unit.owner, killer);
            loss_killers_.emplace(rider.entity_id, std::pair{pending_losses_.size() + 1U, killer});
            pending_losses_.push_back({unit.owner, rider.type_id, killer, 1, event_tick});
            impacts_.value().events.value().push_back(Event{event_tick, EventKind::unit_destroyed,
                unit.owner, 0, rider.entity_id});
        };
        for (const auto& rider : unit.contained) destroy_rider(destroy_rider, rider);
        track_victory_change(&unit, nullptr, true);
        if (killed) note_lost_structure(unit);
        if (loss_ids_.insert(unit.entity_id).second) {
            pay_bounty(unit.type_id, unit.owner, killer);
            loss_killers_.emplace(unit.entity_id, std::pair{pending_losses_.size() + 1U, killer});
            pending_losses_.push_back({unit.owner, unit.type_id, killer, 1, event_tick});
            if (impl_->setup.attract_pool) {
                // MAT-15: a craft is a team member unless it is its own container (a solo ship).
                const bool team_member = craft_prep_ && craft_prep_->craft_squadron
                    && [&] {
                        const auto container = craft_prep_->craft_squadron->find(unit.entity_id);
                        return container != craft_prep_->craft_squadron->end() && container->second != unit.entity_id;
                    }();
                note_pool_return(unit, impl_->garrison_marked(unit.entity_id), team_member);
            }
        }
    }
    return Event{
        .tick = event_tick,
        .kind = kind,
        .player = unit.owner,
        .sequence = 0,
        .unit = unit.entity_id,
        .order = OrderKind::none,
        .reason = RejectReason::none,
        .hardpoint = hardpoint,
    };
}

} // namespace eawr::sim::tactical
