#include "eawr/core/load_profile.hpp"
#include "eawr/core/tick_profile.hpp"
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
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "session_encoding.hpp"
#include "session_canonical.hpp"
#include "checkpoint_fields_internal.hpp" // include-guard: keep (archive template specializations)

namespace eawr::sim::tactical {

namespace {
[[nodiscard]] bool carries_fire_handoff(const session_detail::LiveUnit& unit) noexcept {
    return unit.combat && (unit.combat->handed_target != invalid_entity_id
        || unit.combat->handed_hardpoint != no_hardpoint || unit.combat->formationless);
}
[[nodiscard]] bool carries_ordered_handoff(const session_detail::LiveUnit& unit) noexcept {
    return unit.combat && (unit.combat->ordered_split || unit.combat->ordered_target != invalid_entity_id
        || unit.combat->ordered_hardpoint != no_hardpoint);
}

// FC-61: a turret whose power-up clip has yet to run, or still runs.
[[nodiscard]] bool waits_for_power_up(const session_detail::LiveUnit& unit) noexcept {
    return unit.combat && std::any_of(unit.combat->weapons.begin(), unit.combat->weapons.end(),
        [](const WeaponState& weapon) { return weapon.turret && weapon.turret->power_up_left != 0; });
}
} // namespace

core::Result<std::vector<std::uint8_t>> TacticalSession::save_checkpoint_state() const {
    try {
        checkpoint_detail::Writer out;
        out.parking_sides = !impl_->circle_layout;
        auto live = impl_->sorted_live();
        out.fire_range_bonuses = std::any_of(live.begin(), live.end(), [](const auto& unit) {
            return unit.upgrade_bonuses[6].raw() != 0;
        });
        out.script_invulnerable = std::any_of(live.begin(), live.end(), [](const auto& unit) {
            return unit.script_invulnerable;
        });
        // MV-40: a final facing on a live unit's order or on a queued leg selects the wider order and leg layout.
        out.final_facing = std::any_of(live.begin(), live.end(), [](const auto& unit) {
            return unit.state.order.final_yaw.has_value() || (unit.waypoints && std::any_of(
                unit.waypoints->points.begin(), unit.waypoints->points.end(),
                [](const auto& point) { return point.move.final_yaw.has_value(); }));
        });
        // WAD-27: a live projectile that redirects its damage to random hardpoints selects the wider projectile layout.
        out.random_hardpoints = std::any_of(impl_->projectiles.begin(), impl_->projectiles.end(), [](const auto& projectile) {
            return projectile.damages_random_hardpoints;
        });
        // A live projectile that carries a combat modifier selects the wider projectile layout.
        out.combat_mods = std::any_of(impl_->projectiles.begin(), impl_->projectiles.end(), [](const auto& projectile) {
            return projectile.combat_mod.enabled;
        });
        // WPJ-08: a live projectile under an acceleration selects the wider projectile layout.
        out.accelerating_projectiles = std::any_of(impl_->projectiles.begin(), impl_->projectiles.end(), [](const auto& projectile) {
            return projectile.acceleration.raw() != 0;
        });
        // WDP-02: a live unit that has switched a deploy clip selects the wider ability layout.
        out.deploy_poses = std::any_of(live.begin(), live.end(), [](const auto& unit) {
            return unit.abilities && unit.abilities->deploy_pose.has_value();
        });
        out.hold_fire = std::any_of(live.begin(), live.end(), [](const auto& unit) { return unit.hold_fire; });
        out.suspended_locomotor = std::any_of(live.begin(), live.end(), [](const auto& unit) { return unit.suspended_locomotor; });
        out.script_view = std::any_of(live.begin(), live.end(), [](const auto& unit) { return unit.script_view.has_value(); });
        // FM-28: a squadron holding a group order behind its escort selects the wider squadron layout.
        out.squadron_group_orders = std::any_of(impl_->minds.begin(), impl_->minds.end(),
            [](const auto& entry) { return entry.second.group_order.has_value(); });
        // OR-29: a live unit flying an attack positioning detour selects the wider order layout.
        out.attack_detours = std::any_of(live.begin(), live.end(), [](const auto& unit) { return unit.state.order.detour.has_value(); });
        // TL-20: script reinforcements still waiting.
        out.pending_creations = !impl_->pending_creations.empty();
        // TL-22: units flying out of the battle.
        out.departures = !impl_->departures.empty();
        // FC-78: jamming stamps a later frame can still read.
        out.sensor_jams = !impl_->sensor_jams.empty();
        // PU-06: accounts beaten on land.
        out.beaten_players = !impl_->beaten_players.empty();
        // EX-63: a carried object taken in during the battle.
        out.held_positions = std::any_of(live.begin(), live.end(), [](const auto& unit) { return holds_battle_position(unit.state.contained); });
        // T-10: a ship that handed its weapons a target, or a script-created ship without a formation.
        out.fire_handoffs = std::any_of(live.begin(), live.end(), [](const auto& unit) { return carries_fire_handoff(unit); });
        // A-02: a ship whose attack order handed its target to the hardpoints without opportunity fire while targeting.
        out.ordered_handoffs = std::any_of(live.begin(), live.end(), [](const auto& unit) { return carries_ordered_handoff(unit); });
        // TL-29: a unit whose reveal service a script switched.
        out.reveal_switches = std::any_of(live.begin(), live.end(), [](const auto& unit) {
            return unit.script_view && unit.script_view->reveal_disable_count != 0;
        });
        // TL-16: a scripted arrival still holding at its start.
        out.arrival_holds = std::any_of(impl_->arrivals.begin(), impl_->arrivals.end(), [](const auto& entry) { return entry.second.hold != 0; });
        // FC-61: a turret without base power, or one whose power-up clip still runs.
        out.turret_power_ups = std::any_of(live.begin(), live.end(), [](const auto& unit) { return waits_for_power_up(unit); });
        // Domain 38 base: script-view units archive their direct-creation reference (domain 37 layouts are refused).
        // +1 fire range; +2 script invulnerability; +4 final facing; +8 deploy clips; +16 hold fire; +32 random-hardpoint projectiles; +64 script view flags; +128 combat-modifier projectiles; +256 suspended locomotors; +512 squadron group orders; +1024 attack detours; +2048 pending script creations; +4096 script departures; +8192 held carried objects; +16384 weapon handoffs; +32768 accelerating projectiles; +65536 script reveal switches; +131072 sensor jamming stamps; +262144 arrival holds; +524288 attack-order hardpoint handoffs; +1048576 is reserved; +2097152 turret power-up waits; +33554432 accounts beaten on land. Older layouts are refused.
        const bool changed = impl_->movement_rules != impl_->initial_movement;
        // A reset may leave a previously issued fleet order in flight.
        const bool retained = !changed && !impl_->initial_movement.parking_room
            && (std::any_of(live.begin(), live.end(), [](const auto& unit) { return unit.waypoints && unit.waypoints->fleet; })
                || std::any_of(impl_->searches.begin(), impl_->searches.end(), [](const auto& entry) {
                    return entry.second.search.uses_fleet_rules();
                }));
        out.space_fleet_grouping = changed || retained || impl_->initial_movement.parking_room;
        const bool stances = !impl_->combat.script_stances.empty();
        out(std::uint32_t{38U + (out.fire_range_bonuses ? 1U : 0U) + (out.script_invulnerable ? 2U : 0U)
            + (out.final_facing ? 4U : 0U) + (out.deploy_poses ? 8U : 0U) + (out.hold_fire ? 16U : 0U)
            + (out.random_hardpoints ? 32U : 0U) + (out.script_view ? 64U : 0U) + (out.combat_mods ? 128U : 0U)
            + (out.suspended_locomotor ? 256U : 0U) + (out.squadron_group_orders ? 512U : 0U) + (out.attack_detours ? 1024U : 0U)
            + (out.pending_creations ? 2048U : 0U) + (out.departures ? 4096U : 0U) + (out.held_positions ? 8192U : 0U)
            + (out.fire_handoffs ? 16384U : 0U) + (out.accelerating_projectiles ? 32768U : 0U)
            + (out.reveal_switches ? 65536U : 0U) + (out.sensor_jams ? 131072U : 0U) + (out.arrival_holds ? 262144U : 0U)
            + (out.ordered_handoffs ? 524288U : 0U) + (out.turret_power_ups ? 2097152U : 0U)
            + (impl_->initial_movement.parking_room ? 4194304U : 0U) + (changed ? 8388608U : 0U)
            + (retained ? 16777216U : 0U) + (out.space_fleet_grouping && out.parking_sides ? 33554432U : 0U)
            + (out.beaten_players ? 67108864U : 0U)
            + (stances ? 134217728U : 0U)});
        if (changed) out(impl_->movement_rules);
        if (stances) out(impl_->combat.script_stances);
        checkpoint_detail::Access::state(out, std::as_const(*impl_));
        out(live);
        out(checkpoint_detail::Access::visibility(*impl_));
        out(static_cast<std::uint64_t>(impl_->searches.size()));
        for (const auto& [id, search] : impl_->searches) {
            out(id, SpacePathService::checkpoint(search.search), search.frame, search.target, search.max_speed, search.inputs, search.plan);
        }
        out(encode_retreat_state(impl_->retreat_state), impl_->midbattle_solve);
        if (impl_->setup.controllers) {
            out(std::uint32_t{0x4c525443U}, std::uint32_t{4}, *impl_->setup.controllers,
                static_cast<std::uint64_t>(live.size()));
            for (const auto& unit : live)
                out(unit.state.entity_id, unit.state.controller_seat.value, unit.state.control,
                    unit.abilities ? unit.abilities->pending_buzz_controller.value : 0U);
            out(static_cast<std::uint64_t>(impl_->ledgers.size()));
            for (const auto& ledger : impl_->ledgers) {
                out(ledger.player);
                for (const auto& queue : ledger.queues) {
                    out(static_cast<std::uint64_t>(queue.size()));
                    for (const auto& entry : queue) out(entry.entry_id, entry.controller_seat.value);
                }
                out(static_cast<std::uint64_t>(ledger.pool_controllers.size()));
                for (const auto& [token, seat] : ledger.pool_controllers) out(token, seat.value);
            }
            out(static_cast<std::uint64_t>(impl_->respawns.size()));
            for (const auto& [due, batch] : impl_->respawns) {
                out(due, static_cast<std::uint64_t>(batch.objects.size()));
                for (const auto& request : batch.objects) out(request.controller_seat.value);
            }
            out(static_cast<std::uint64_t>(impl_->spawners.size()));
            for (const auto& [id, spawner] : impl_->spawners) out(id, spawner.controller_output_ordinal);
        }
        return core::Result<std::vector<std::uint8_t>>::success(std::move(out.bytes));
    } catch (const checkpoint_detail::Invalid& error) {
        return core::Result<std::vector<std::uint8_t>>::failure(detail::diagnostic(diagnostic_codes::resource_limit, error.what()));
    }
}

core::Result<void> TacticalSession::load_checkpoint_state(const std::span<const std::uint8_t> bytes) {
    if (impl_->object_turn_running) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "load_checkpoint_state during an object-turn provider call"));
    }
    try {
        checkpoint_detail::Reader in(bytes);
        std::uint32_t version{};
        in(version);
        const bool stances = version >= 134217728U;
        if (stances) version -= 134217728U;
        in.beaten_players = version >= 67108864U;
        if (in.beaten_players) version -= 67108864U;
        const bool sides = version >= 33554432U;
        if (sides) version -= 33554432U;
        const bool retained = version >= 16777216U;
        if (retained) version -= 16777216U;
        const bool changed = version >= 8388608U;
        if (changed) version -= 8388608U;
        in.space_fleet_grouping = changed || retained || impl_->initial_movement.parking_room;
        if (sides && !in.space_fleet_grouping) throw checkpoint_detail::Invalid("incompatible parking checkpoint");
        in.parking_sides = sides;
        // Early side-aware saves with a live enable wrote the new state bit but
        // still used an untagged journal. The state bit identifies their rules.
        if (sides && impl_->parking_transition == max_ticks) impl_->parking_transition.reset();
        if (in.space_fleet_grouping || impl_->parking_transition) {
            impl_->circle_layout = !sides && (in.space_fleet_grouping || impl_->parking_transition == max_ticks);
            impl_->initial_movement.sides = impl_->circle_layout ? motion_detail::whole(1) : SpaceMovementRules{}.sides;
        }
        if (impl_->initial_movement.parking_room) {
            if (version < 4194304U) throw checkpoint_detail::Invalid("fleet grouping rule mismatch");
            version -= 4194304U;
        }
        // Bit 1048576 is reserved for another record and refused until it is written.
        if (version < 38U || version > 3145765U || ((version - 38U) & 1048576U) != 0) throw checkpoint_detail::Invalid("unsupported child state domain");
        in.fire_range_bonuses = (version - 38U) % 2U == 1U;
        in.script_invulnerable = (version - 38U) % 4U >= 2U;
        in.final_facing = (version - 38U) % 8U >= 4U;
        in.deploy_poses = (version - 38U) % 16U >= 8U;
        in.hold_fire = (version - 38U) % 32U >= 16U;
        in.random_hardpoints = (version - 38U) % 64U >= 32U;
        in.script_view = (version - 38U) % 128U >= 64U;
        in.combat_mods = (version - 38U) % 256U >= 128U;
        in.suspended_locomotor = (version - 38U) % 512U >= 256U;
        in.squadron_group_orders = (version - 38U) % 1024U >= 512U;
        in.attack_detours = (version - 38U) % 2048U >= 1024U;
        in.pending_creations = (version - 38U) % 4096U >= 2048U;
        in.departures = (version - 38U) % 8192U >= 4096U;
        in.held_positions = (version - 38U) % 16384U >= 8192U;
        in.fire_handoffs = (version - 38U) % 32768U >= 16384U;
        in.accelerating_projectiles = (version - 38U) % 65536U >= 32768U;
        in.reveal_switches = (version - 38U) % 131072U >= 65536U;
        in.sensor_jams = (version - 38U) % 262144U >= 131072U;
        in.arrival_holds = (version - 38U) % 524288U >= 262144U;
        in.ordered_handoffs = (version - 38U) % 1048576U >= 524288U;
        in.turret_power_ups = version - 38U >= 2097152U;
        const auto cursors = impl_->last_submitted;
        auto movement = impl_->initial_movement;
        if (changed) {
            in(movement);
            if (movement == impl_->initial_movement || movement.route_box > SpaceRouteBox::always
                || movement.parking_hull_factor.raw() < 0 || movement.parking_turning_factor.raw() < 0
                || movement.parking_hull_factor > motion_detail::whole(max_motion_rate)
                || movement.parking_turning_factor > motion_detail::whole(max_motion_rate)
                || movement.sides.raw() < math::Fixed::scale / 2 || movement.sides > motion_detail::whole(1)
                || movement.scatter_factor < motion_detail::whole(1) || movement.scatter_factor > motion_detail::whole(100)
                || movement.minimum_turning_speed.raw() < (math::Fixed::scale + 10) / 20
                || movement.minimum_turning_speed > motion_detail::whole(1))
                throw checkpoint_detail::Invalid("invalid space movement rules");
        }
        auto& overrides = impl_->combat.script_stances;
        overrides.clear();
        if (stances) {
            const auto& players = impl_->setup.players;
            const auto count = in.count(players.size() * players.size());
            if (!impl_->setup.story || !count) throw checkpoint_detail::Invalid("invalid script stance block");
            const auto player = [&](PlayerId id) {
                return std::find_if(players.begin(), players.end(), [&](const Player& p) { return p.player_id == id; });
            };
            for (std::uint64_t index = 0; index < count; ++index) {
                std::pair<PlayerId, PlayerId> pair;
                bool ally{};
                in(pair, ally);
                const auto from = player(pair.first), to = player(pair.second);
                if (from == players.end() || to == players.end() || from == to || (from->commandable() && to->commandable())
                    || (!overrides.empty() && pair <= overrides.rbegin()->first))
                    throw checkpoint_detail::Invalid("invalid script stance pair");
                overrides.emplace_hint(overrides.end(), pair, ally);
            }
        }
        impl_->apply_movement_rules(movement);
        checkpoint_detail::Access::state(in, *impl_);
        if (impl_->setup.story)
            if (auto bound = impl_->restore_difficulty(); !bound) return bound;
        impl_->launch_carriers.clear(); // #10110: not saved; the loaded state's units are other births
        // OA-01: "opening" is not saved; the setup's opening set says which unscripted arrivals are the battle's own.
        for (auto& [id, arrival] : impl_->arrivals) arrival.opening = !arrival.scripted && impl_->opening_arrival_member(id);
        if (in.arrival_holds && std::none_of(impl_->arrivals.begin(), impl_->arrivals.end(), [](const auto& entry) { return entry.second.hold != 0; }))
            throw checkpoint_detail::Invalid("noncanonical empty arrival-hold domain");
        for (const auto& entry : impl_->arrivals)
            if (const auto& arrival = entry.second; arrival.hold != 0
                && (!arrival.scripted || arrival.frame != 0 || arrival.hold > script_arrival_delay_max - 25U))
                throw checkpoint_detail::Invalid("invalid arrival hold");
        if (in.departures && impl_->departures.empty())
            throw checkpoint_detail::Invalid("noncanonical empty script-departure domain");
        for (const auto& [id, departure] : impl_->departures)
            if (departure.frames_left == 0 || departure.frames_left > departure_frames || impl_->arrivals.contains(id))
                throw checkpoint_detail::Invalid("invalid script departure");
        if (in.sensor_jams && impl_->sensor_jams.empty())
            throw checkpoint_detail::Invalid("noncanonical empty sensor-jamming domain");
        for (const auto& [id, stamp] : impl_->sensor_jams)
            if (id == invalid_entity_id || stamp >= impl_->completed_tick
                || impl_->completed_tick - stamp >= impl_->abilities.sensor_jam_frames)
                throw checkpoint_detail::Invalid("invalid sensor-jamming stamp");
        if (in.beaten_players && impl_->beaten_players.empty())
            throw checkpoint_detail::Invalid("noncanonical empty beaten-player domain");
        for (const auto player : impl_->beaten_players)
            if (impl_->setup.domain != BattleDomain::land || impl_->economy.ground_structures.empty()
                || std::none_of(impl_->ledgers.begin(), impl_->ledgers.end(), [&](const auto& ledger) { return ledger.player == player; }))
                throw checkpoint_detail::Invalid("invalid beaten player");
        if (in.pending_creations && impl_->pending_creations.empty())
            throw checkpoint_detail::Invalid("noncanonical empty pending-creation domain");
        {
            std::set<std::uint64_t> waiting;
            const auto battle_player = [&](const PlayerId id) {
                return std::any_of(impl_->setup.players.begin(), impl_->setup.players.end(), [&](const auto& row) { return row.player_id == id; });
            };
            for (const auto& entry : impl_->pending_creations)
                if (!script_creation_polled(entry.payload.reinforcement) || !valid_script_creation_flags(entry.payload.reinforcement)
                    || (entry.payload.identity & script_creation_namespace) == 0 || entry.payload.identity == script_creation_namespace
                    || !battle_player(entry.issuer) || !battle_player(entry.payload.owner) || !waiting.insert(entry.payload.identity).second)
                    throw checkpoint_detail::Invalid("invalid pending script creation");
        }
        if (in.squadron_group_orders && std::none_of(impl_->minds.begin(), impl_->minds.end(),
                [](const auto& entry) { return entry.second.group_order.has_value(); }))
            throw checkpoint_detail::Invalid("noncanonical empty squadron group-order domain");
        // SAE-10: a reinforcement whose search failed advanced its issuer's cursor but is never recorded, so the
        // saved cursor may lead the sealed log's, and only to a command keyed to a tick that has already executed.
        for (const auto& [player, key] : cursors) {
            const auto saved = impl_->last_submitted.find(player);
            if (saved == impl_->last_submitted.end() || saved->second < key)
                throw checkpoint_detail::Invalid("command cursors disagree with sealed log");
        }
        for (const auto& [player, key] : impl_->last_submitted) {
            const auto sealed = cursors.find(player);
            if ((sealed == cursors.end() || sealed->second != key)
                && (key.first >= impl_->completed_tick || std::none_of(impl_->setup.players.begin(), impl_->setup.players.end(),
                    [id = player](const auto& row) { return row.player_id == id; })))
                throw checkpoint_detail::Invalid("command cursors disagree with sealed log");
        }
        if (impl_->committed_bonus_profiles.size() != impl_->ownership_keys.size())
            throw checkpoint_detail::Invalid("bonus profile census disagrees with content");
        for (const auto& source : impl_->command_ledger.sources)
            if (source.profile >= impl_->economy.command_bonuses.size()) throw checkpoint_detail::Invalid("invalid command bonus profile");
        for (std::size_t i = 0; i < impl_->command_ledger.lasting.size(); ++i) {
            const auto& row = impl_->command_ledger.lasting[i];
            const auto* before = i == 0 ? nullptr : &impl_->command_ledger.lasting[i - 1];
            if (row.source == invalid_entity_id || row.profile >= impl_->economy.command_bonuses.size()
                || !impl_->economy.command_bonuses[row.profile].battlefield || !impl_->economy.command_bonuses[row.profile].reverse
                || impl_->player_of(row.owner) == nullptr
                || (before && std::pair{before->source, before->profile} >= std::pair{row.source, row.profile}))
                throw checkpoint_detail::Invalid("invalid lasting player modifier");
        }
        for (const auto& [id, sources] : impl_->command_ledger.recipients) {
            static_cast<void>(id);
            for (const auto source : sources) if (source >= impl_->command_ledger.sources.size())
                throw checkpoint_detail::Invalid("invalid command bonus recipient");
        }
        std::vector<LiveUnit> live;
        in(live);
        if (in.fire_range_bonuses && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.upgrade_bonuses[6].raw() != 0;
            })) throw checkpoint_detail::Invalid("noncanonical empty fire-range domain");
        if (in.script_invulnerable && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.script_invulnerable;
            })) throw checkpoint_detail::Invalid("noncanonical empty script-invulnerable domain");
        if (in.deploy_poses && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.abilities && unit.abilities->deploy_pose.has_value();
            })) throw checkpoint_detail::Invalid("noncanonical empty deploy-pose domain");
        if (in.hold_fire && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.hold_fire;
            })) throw checkpoint_detail::Invalid("noncanonical empty hold-fire domain");
        if (in.fire_handoffs && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return carries_fire_handoff(unit);
            })) throw checkpoint_detail::Invalid("noncanonical empty weapon-handoff domain");
        if (in.ordered_handoffs && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return carries_ordered_handoff(unit);
            })) throw checkpoint_detail::Invalid("noncanonical empty attack-order handoff domain");
        for (const auto& unit : live)
            if (unit.combat && !unit.combat->ordered_split
                && (unit.combat->ordered_target != invalid_entity_id || unit.combat->ordered_hardpoint != no_hardpoint))
                throw checkpoint_detail::Invalid("attack-order handoff without its split");
        if (in.suspended_locomotor && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.suspended_locomotor;
            })) throw checkpoint_detail::Invalid("noncanonical empty suspended-locomotor domain");
        if (in.script_view && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.script_view.has_value();
            })) throw checkpoint_detail::Invalid("noncanonical empty script-view domain");
        if (in.reveal_switches && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.script_view && unit.script_view->reveal_disable_count != 0;
            })) throw checkpoint_detail::Invalid("noncanonical empty reveal-switch domain");
        if (std::any_of(live.begin(), live.end(), [](const auto& unit) { return unit.script_view && unit.script_view->reveal_disable_count < -1; }))
            throw checkpoint_detail::Invalid("invalid reveal disable counter");
        if (in.turret_power_ups && std::none_of(live.begin(), live.end(), [](const auto& unit) { return waits_for_power_up(unit); }))
            throw checkpoint_detail::Invalid("noncanonical empty turret power-up domain");
        if (in.held_positions && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return holds_battle_position(unit.state.contained);
            })) throw checkpoint_detail::Invalid("noncanonical empty held-position domain");
        if (in.final_facing && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.state.order.final_yaw.has_value() || (unit.waypoints && std::any_of(
                    unit.waypoints->points.begin(), unit.waypoints->points.end(),
                    [](const auto& point) { return point.move.final_yaw.has_value(); }));
            })) throw checkpoint_detail::Invalid("noncanonical empty final-facing domain");
        if (in.attack_detours && std::none_of(live.begin(), live.end(), [](const auto& unit) {
                return unit.state.order.detour.has_value();
            })) throw checkpoint_detail::Invalid("noncanonical empty attack-detour domain");
        if (in.random_hardpoints && std::none_of(impl_->projectiles.begin(), impl_->projectiles.end(), [](const auto& projectile) {
                return projectile.damages_random_hardpoints;
            })) throw checkpoint_detail::Invalid("noncanonical empty random-hardpoint domain");
        if (in.combat_mods && std::none_of(impl_->projectiles.begin(), impl_->projectiles.end(), [](const auto& projectile) {
                return projectile.combat_mod.enabled;
            })) throw checkpoint_detail::Invalid("noncanonical empty combat-modifier domain");
        if (in.accelerating_projectiles && std::none_of(impl_->projectiles.begin(), impl_->projectiles.end(), [](const auto& projectile) {
                return projectile.acceleration.raw() != 0;
            })) throw checkpoint_detail::Invalid("noncanonical empty accelerating-projectile domain");
        checkpoint_detail::Access::PublishedVisibility visibility;
        in(visibility);
        if (impl_->completed_tick > max_ticks || live.size() > max_units) throw checkpoint_detail::Invalid("state exceeds tactical limits");
        // #12485: the tick reads the economy rules of each ledger's player without a check.
        for (std::size_t i = 0; i < impl_->ledgers.size(); ++i)
            if (!impl_->economy.player(impl_->ledgers[i].player)
                || (i != 0 && impl_->ledgers[i - 1].player >= impl_->ledgers[i].player))
                throw checkpoint_detail::Invalid("invalid player ledger");
        std::set<std::uint64_t> script_identities;
        // A direct-created upgrade's physical object ID belongs to it alone: never a live unit or another held object.
        std::set<EntityId> live_ids;
        for (const auto& unit : live) live_ids.insert(unit.state.entity_id);
        std::map<EntityId, std::size_t> held_objects;
        for (const auto& account : impl_->ledgers) for (const auto& held : account.completed)
            if (held.object != 0) ++held_objects[held.object];
        for (const auto& account : impl_->ledgers) for (const auto& held : account.completed) {
            if (held.script_identity == 0) continue;
            const auto* profile = impl_->economy.upgrade(held.type);
            if ((held.script_identity & script_creation_namespace) == 0
                || held.script_identity == script_creation_namespace || held.station != 0 || held.object == 0
                || (impl_->next_id != 0 && held.object >= impl_->next_id) || !profile || !profile->script_creatable()
                || live_ids.contains(held.object) || held_objects[held.object] != 1
                || !script_identities.insert(held.script_identity).second)
                throw checkpoint_detail::Invalid("invalid direct-created upgrade identity");
        }
        EntityId previous = 0;
        for (auto& unit : live) {
            if (unit.state.entity_id <= previous || (impl_->next_id != 0 && unit.state.entity_id >= impl_->next_id)
                || !std::binary_search(impl_->setup.players.begin(), impl_->setup.players.end(), unit.state.owner,
                    [](const auto& a, const auto& b) {
                        if constexpr (std::is_same_v<std::decay_t<decltype(a)>, Player>) return a.player_id < b;
                        else return a < b.player_id;
                    })) throw checkpoint_detail::Invalid("invalid live unit identity or owner");
            previous = unit.state.entity_id;
            if (!math::to_matrix(unit.state.rotation, unit.state.position)) throw checkpoint_detail::Invalid("invalid live unit transform");
            const auto* base = impl_->base_profile(unit.state.owner, unit.state.type_id);
            if (unit.upgraded_durability) {
                if (!base || !unit.durability || unit.upgraded_durability->hardpoints.size() != base->hardpoints.size())
                    throw checkpoint_detail::Invalid("upgraded durability binding disagrees with content");
                auto expected = *base;
                expected.max_hull = unit.upgraded_durability->max_hull;
                expected.max_shields = unit.upgraded_durability->max_shields;
                expected.max_energy = unit.upgraded_durability->max_energy;
                for (std::size_t i = 0; i < expected.hardpoints.size(); ++i)
                    expected.hardpoints[i].max_health = unit.upgraded_durability->hardpoints[i].max_health;
                if (expected != *unit.upgraded_durability)
                    throw checkpoint_detail::Invalid("upgraded durability shape disagrees with content");
            }
            if (unit.durability) {
                if (!base || unit.durability->hardpoints.size() != base->hardpoints.size())
                    throw checkpoint_detail::Invalid("durability binding disagrees with content");
                // #12485: both lists are empty until a repair or a station upgrade sizes them to the hardpoints.
                const auto bound = [&](const std::size_t rows) { return rows == 0 || rows == base->hardpoints.size(); };
                if (!bound(unit.durability->repairing_players.size()) || !bound(unit.durability->disabled.size()))
                    throw checkpoint_detail::Invalid("hardpoint repair rows disagree with content");
            }
            if (unit.abilities) {
                const auto* profile = impl_->abilities.find(unit.state.type_id);
                if (!profile || unit.abilities->slots.size() != profile->abilities.size()
                    || unit.abilities->special.slots.size() != profile->special.size())
                    throw checkpoint_detail::Invalid("ability binding disagrees with content");
            }
            if (unit.combat) {
                const auto* profile = impl_->combat.find(unit.state.type_id);
                if (!profile || unit.combat->weapons.size() != profile->weapons.size())
                    throw checkpoint_detail::Invalid("combat binding disagrees with content");
                for (std::size_t index = 0; index < profile->weapons.size(); ++index) {
                    const auto& gun = profile->weapons[index];
                    if (impl_->setup.domain == BattleDomain::land
                        && unit.combat->weapons[index].turret.has_value() != gun.object_turret_required)
                        throw checkpoint_detail::Invalid("land object turret state disagrees with content");
                    if (const auto& turret = unit.combat->weapons[index].turret; turret && turret->power_up_left > gun.object_turret_power_up_frames)
                        throw checkpoint_detail::Invalid("turret power-up wait disagrees with content");
                    const bool needs_pose = gun.requires_manual_target || gun.manual_turret_required;
                    if (unit.combat->weapons[index].manual.has_value() != needs_pose
                        || (needs_pose && base && !unit.durability))
                        throw checkpoint_detail::Invalid("manual weapon or turret state disagrees with content");
                }
            }
        }
        for (const auto& [id, spawner] : impl_->spawners) {
            const auto found = std::lower_bound(live.begin(), live.end(), id,
                [](const auto& unit, const EntityId value) { return unit.state.entity_id < value; });
            if (found == live.end() || found->state.entity_id != id)
                throw checkpoint_detail::Invalid("hangar binding has no live unit");
            const auto* profile = spawner.selected_tech
                ? impl_->motion.squadrons.find_spawner_at_tech(found->state.type_id, found->state.owner, *spawner.selected_tech)
                : impl_->motion.squadrons.find_spawner(found->state.type_id, found->state.owner);
            if (!profile || (spawner.ready && spawner.entries.size() != profile->entries.size()))
                throw checkpoint_detail::Invalid("hangar binding disagrees with content");
        }
        const bool saved_reveal = impl_->tracks_player_reveal();
        const bool derived_land_defence = !saved_reveal && impl_->land
            && std::any_of(impl_->economy.command_bonuses.begin(), impl_->economy.command_bonuses.end(),
                [](const auto& profile) { return profile.battlefield && profile.bonus.percentages[4].raw() != 0; });
        if (saved_reveal || impl_->tracks_player_effects() || derived_land_defence) {
            auto derived = impl_->update_command_ledger(live, impl_->next_id, InlineExecutor{});
            if (derived && derived_land_defence)
                impl_->command_ledger.battlefield_defence = derived.value().battlefield_defence;
            if (!derived || derived.value().battlefield_defence != impl_->command_ledger.battlefield_defence
                || derived.value().reveal_multipliers != impl_->command_ledger.reveal_multipliers
                || derived.value().stealth_categories != impl_->command_ledger.stealth_categories
                || derived.value().capture_adjustments != impl_->command_ledger.capture_adjustments
                || derived.value().special_weapon_players != impl_->command_ledger.special_weapon_players)
                throw checkpoint_detail::Invalid("player modifier ledger disagrees with its live sources");
            if (impl_->tracks_player_reveal()) {
                for(std::size_t i=impl_->setup.players.size();i<impl_->last_fog_multipliers.size();++i)
                    if(impl_->last_fog_multipliers[i]!=math::Fixed{}) throw checkpoint_detail::Invalid("invalid last-fog multiplier cache");
                impl_->fog_modifiers_dirty=impl_->fog_multipliers(impl_->command_ledger)!=impl_->last_fog_multipliers;
            }
        }
        const auto search_count = in.count();
        impl_->searches.clear();
        EntityId previous_search = 0;
        for (std::uint64_t i = 0; i < search_count; ++i) {
            EntityId id{};
            SpacePathService::Checkpoint saved;
            std::uint64_t frame{};
            math::Vec3 target{};
            std::optional<math::Fixed> max_speed;
            Impl::PathInputs inputs;
            std::optional<MotionState> plan;
            in(id, saved, frame, target, max_speed, inputs, plan);
            if (id <= previous_search || saved.entity != id) throw checkpoint_detail::Invalid("invalid sliced search identity");
            previous_search = id;
            auto search = SpacePathService::restore(impl_->motion, saved, impl_->map_box.move_bounds);
            if (!search) throw checkpoint_detail::Invalid(search.error().message);
            impl_->searches.emplace(id, Impl::SlicedSearch{std::move(search).value(), frame, target, max_speed, inputs, plan});
        }
        std::vector<std::uint8_t> retreat_bytes;
        in(retreat_bytes, impl_->midbattle_solve);
        auto retreat_saved = decode_retreat_state(retreat_bytes);
        if (!retreat_saved || (!impl_->retreat && retreat_saved.value().phase != RetreatPhase::idle)
            || (impl_->midbattle_solve && (!impl_->retreat || !impl_->teams.contains(*impl_->midbattle_solve))))
            throw checkpoint_detail::Invalid("invalid campaign retreat state");
        impl_->retreat_state = std::move(retreat_saved).value();
        for (auto& unit : live) impl_->refresh_damage_modes(unit);
        if (impl_->setup.controllers) {
            std::uint32_t tag{}, extension_version{};
            std::uint64_t count{};
            in(tag, extension_version);
            if (tag != 0x4c525443U || extension_version != 4)
                throw checkpoint_detail::Invalid("invalid checkpoint controller section");
            BattleControllerPolicy effective;
            in(effective, count);
            if (count != live.size()) throw checkpoint_detail::Invalid("invalid checkpoint controller count");
            auto recorded = initial_setup();
            for (const auto& [key, command] : impl_->pending) {
                if (key.tick >= impl_->completed_tick) break;
                if (std::holds_alternative<BattleControlPayload>(command.payload))
                    if (auto applied = detail::apply_battle_control_policy(recorded, command); !applied)
                        throw checkpoint_detail::Invalid(applied.error().message);
            }
            if (*recorded.controllers != effective)
                throw checkpoint_detail::Invalid("effective controller roster differs from sealed transitions");
            impl_->setup.controllers = std::move(effective);
            const auto binding_valid = [&](const PlayerId owner, const SeatId seat, const bool zero_allowed) {
                if (seat.value == 0) return zero_allowed;
                return std::any_of(impl_->setup.controllers->seats.begin(), impl_->setup.controllers->seats.end(),
                    [&](const auto& row) { return row.player == owner && row.seat == seat; });
            };
            const auto no_controller = [&](const PlayerId owner) {
                return impl_->output_controller(owner, {}, 0).value == 0;
            };
            TacticalSetup controller_setup = impl_->setup;
            controller_setup.units.clear();
            for (auto& unit : live) {
                EntityId id{};
                SeatId pending;
                in(id, unit.state.controller_seat.value, unit.state.control, pending.value);
                if (id != unit.state.entity_id) throw checkpoint_detail::Invalid("checkpoint controller identity mismatch");
                const bool has_request = unit.abilities && unit.abilities->pending_buzz_position;
                if (!has_request && pending.value != 0)
                    throw checkpoint_detail::Invalid("controller has no pending ability request");
                if (has_request) {
                    const auto* profile = impl_->buzz_profile(unit.state.type_id);
                    if (profile == nullptr || !binding_valid(unit.state.owner, pending,
                            no_controller(unit.state.owner) || impl_->shared_controller_type(profile->droid_type)))
                        throw checkpoint_detail::Invalid("invalid pending ability controller");
                }
                if (unit.abilities) unit.abilities->pending_buzz_controller = pending;
                controller_setup.units.push_back(unit.state);
            }
            in(count);
            if (count != impl_->ledgers.size()) throw checkpoint_detail::Invalid("controller ledger count mismatch");
            for (auto& ledger : impl_->ledgers) {
                PlayerId player{};
                in(player);
                if (player != ledger.player) throw checkpoint_detail::Invalid("controller ledger identity mismatch");
                for (auto& queue : ledger.queues) {
                    in(count);
                    if (count != queue.size()) throw checkpoint_detail::Invalid("controller queue count mismatch");
                    for (auto& entry : queue) {
                        std::uint64_t entry_id{};
                        in(entry_id, entry.controller_seat.value);
                        if (entry_id != entry.entry_id || !binding_valid(ledger.player, entry.controller_seat, no_controller(ledger.player)))
                            throw checkpoint_detail::Invalid("invalid queued output controller");
                    }
                }
                in(count);
                if (count > ledger.pool_tokens.size()) throw checkpoint_detail::Invalid("excess pooled output controllers");
                ledger.pool_controllers.clear();
                const std::set<std::uint64_t> pool_tokens(ledger.pool_tokens.begin(), ledger.pool_tokens.end());
                std::uint64_t previous_token{};
                for (std::uint64_t index = 0; index < count; ++index) {
                    std::uint64_t token{};
                    SeatId seat;
                    in(token, seat.value);
                    if (token <= previous_token || !binding_valid(ledger.player, seat, false)
                        || !pool_tokens.contains(token))
                        throw checkpoint_detail::Invalid("invalid pooled output controller");
                    ledger.pool_controllers.emplace(token, seat);
                    previous_token = token;
                }
            }
            in(count);
            if (count != impl_->respawns.size()) throw checkpoint_detail::Invalid("controller respawn count mismatch");
            for (auto& [due, batch] : impl_->respawns) {
                std::uint64_t frame{}, objects{};
                in(frame, objects);
                if (frame != due || objects != batch.objects.size()) throw checkpoint_detail::Invalid("controller respawn identity mismatch");
                for (auto& request : batch.objects) {
                    in(request.controller_seat.value);
                    if (!binding_valid(request.owner, request.controller_seat,
                            no_controller(request.owner) || impl_->shared_controller_type(request.type)))
                        throw checkpoint_detail::Invalid("invalid respawn controller");
                }
            }
            in(count);
            if (count != impl_->spawners.size()) throw checkpoint_detail::Invalid("controller spawner count mismatch");
            for (auto& [id, spawner] : impl_->spawners) {
                EntityId saved_id{};
                in(saved_id, spawner.controller_output_ordinal);
                if (saved_id != id) throw checkpoint_detail::Invalid("controller spawner identity mismatch");
            }
            controller_setup.squadrons = impl_->squadrons.copy();
            if (auto valid = validate_controllers(controller_setup); !valid)
                throw checkpoint_detail::Invalid(valid.error().message);
        }
        if (in.remaining() != 0) throw checkpoint_detail::Invalid("trailing child-state bytes");
        // The factory submitted the sealed log. Move its past commands into the immutable record.
        impl_->executed.clear();
        impl_->order_tally = {};
        impl_->debug_applied.clear(); // the results of the restored past commands are not known here
        impl_->debug_scanned = 0;
        impl_->debug_use = {};
        for (auto it = impl_->pending.begin(); it != impl_->pending.end() && it->first.tick < impl_->completed_tick;) {
            impl_->executed.push_back(it->second);
            it = impl_->pending.erase(it);
        }
        // #10201: a paused-frame call-in the log marked ran in the saved state, up to and including the frame the state was saved
        // in (its key is the completed tick, so it is still queued here): it is a past command, not one to run again.
        for (auto due = impl_->paused_frame_due.begin(); due != impl_->paused_frame_due.end();) {
            if (due->tick > impl_->completed_tick) { ++due; continue; }
            if (const auto queued = impl_->pending.find(*due); queued != impl_->pending.end()) {
                impl_->executed.push_back(queued->second);
                impl_->pending.erase(queued);
            }
            if (due->tick == impl_->completed_tick) impl_->paused_frame_tick_open = true;
            impl_->paused_frame_ran.insert(*due);
            due = impl_->paused_frame_due.erase(due);
        }
        // #3644: the factory also submitted the object-turn uses of the past ticks.
        impl_->object_turns_executed.clear();
        while (!impl_->object_turn_pending.empty() && impl_->object_turn_pending.begin()->second.tick < impl_->completed_tick) {
            impl_->object_turns_executed.push_back(impl_->object_turn_pending.begin()->second);
            impl_->object_turn_pending.erase(impl_->object_turn_pending.begin());
        }
        impl_->upgrade_on_step = impl_->circle_layout;
        if (impl_->setup.legacy_fleet_wheel && !impl_->turn_transition)
            impl_->turn_transition = impl_->completed_tick;
        impl_->rebuild(live, false);
        impl_->publish_staged(live, {}, {}, true);
        checkpoint_detail::Access::restore_visibility(*impl_, visibility);
        // V-04: the restored grids were marked with the restored story teams (TL-24).
        if (impl_->fog) {
            auto players = impl_->setup.players;
            for (auto& player : players)
                for (const auto& row : impl_->story_world.teams) if (row.player == player.player_id) player.team_id = row.team;
            impl_->fog->set_teams(players);
        }
        return core::Result<void>::success();
    } catch (const checkpoint_detail::Invalid& error) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, error.what()));
    }
}

namespace session_detail {

[[nodiscard]] InstanceDurability durability_status(
    const DurabilityProfile& profile, const DurabilityTable& table, const DurabilityState& state) {
    const auto& rules = table.rules;
    InstanceDurability status;
    if (table.damage && profile.max_shields.raw() > 0) {
        status.shields = state.shields;
        status.max_shields = profile.max_shields;
    }
    if (table.damage && profile.powered && profile.max_energy.raw() > 0) {
        status.energy = state.energy;
        status.max_energy = profile.max_energy;
    }
    status.hull = state.hull;
    status.max_hull = profile.max_hull;
    status.max_speed_factor = max_speed_factor(profile, rules, state);
    if (profile.max_speed) {
        // validate_durability bounds the speed and keeps the factor at most 1, so this fits.
        status.max_speed = math::multiply(*profile.max_speed, status.max_speed_factor).value();
    }
    status.engines_online = engines_online(profile, state);
    status.shields_online = status.shield_generator_online = shields_online(profile, state);
    status.launch_ready = launch_ready(profile, state);
    status.hardpoints.reserve(profile.hardpoints.size());
    for (std::size_t index = 0; index < profile.hardpoints.size(); ++index) {
        status.hardpoints.push_back(HardpointStatus{
            profile.hardpoints[index].role,
            hardpoint_state(profile, rules, state, index),
            !hardpoint_destroyed(profile, state, index) && !hardpoint_disabled(state, index),
            state.hardpoints[index],
            profile.hardpoints[index].max_health,
            index < state.repairing_players.size() ? state.repairing_players[index] : std::vector<PlayerId>{},
        });
    }
    return status;
}

} // namespace session_detail

TacticalSession::PredictionPathWork TacticalSession::prediction_path_work() const noexcept {
    return {impl_->predicted_path_visits, impl_->predicted_path_builds, impl_->predicted_paths.size()};
}

// PL-01: a ship that flies a move plan with a locomotor profile; fighters and units at rest have none.
bool TacticalSession::Impl::flies_plan(const LiveUnit& unit) const {
    return unit.motion && unit.motion->kind == MotionKind::path && unit.motion->nodes.size() >= 2
        && motion.find(unit.state.type_id) != nullptr;
}

// PL-01: the shared copy of the unit's plan when the cache holds one with the same stamp. Every planner sets
// the start tick when it stores nodes, so a plan that stands has the stamp it was copied with: start tick,
// target, node count and the second and last node. O(1) per moving ship per tick.
std::shared_ptr<const PredictedPath> TacticalSession::Impl::cached_plan(const LiveUnit& unit) const {
    const auto found = predicted_paths.find(unit.state.entity_id);
    if (found == predicted_paths.end()) return {};
    const auto& entry = found->second;
    const auto& copy = entry.path->nodes;
    const auto& nodes = unit.motion->nodes;
    const auto same_node = [](const PredictedPathNode& a, const PathNode& b) {
        return a.frame == b.frame && a.position == b.position && a.yaw == b.yaw && a.speed == b.speed;
    };
    const bool same = entry.start_tick == unit.motion->start_tick && entry.target == unit.motion->target
        && copy.size() == nodes.size() && same_node(copy[1], nodes[1]) && same_node(copy.back(), nodes.back());
    return same ? entry.path : nullptr;
}

// PL-01: copies the plan once and keeps it for the snapshots that follow. Serial only.
std::shared_ptr<const PredictedPath> TacticalSession::Impl::remember_plan(const LiveUnit& unit) {
    auto path = std::make_shared<PredictedPath>();
    path->nodes.reserve(unit.motion->nodes.size());
    for (const auto& node : unit.motion->nodes) path->nodes.push_back({node.frame, node.position, node.yaw, node.speed});
    ++predicted_path_builds;
    return predicted_paths.insert_or_assign(unit.state.entity_id,
        session_detail::SessionStorePublication::PredictedPathEntry{std::move(path), unit.motion->start_tick, unit.motion->target})
        .first->second.path;
}

// PL-01: drops the plans of units that no longer exist. Serial, every 128 ticks.
void TacticalSession::Impl::sweep_plans() {
    std::erase_if(predicted_paths, [this](const auto& entry) { return !handles.contains(entry.first); });
}

void TacticalSession::Impl::sweep_launch_carriers() {
    std::erase_if(launch_carriers, [this](const auto& entry) {
        return !handles.contains(entry.first) || !handles.contains(entry.second);
    });
}

void TacticalSession::Impl::publish_staged(const std::vector<LiveUnit>& live, std::vector<Event> events,
    std::vector<CombatEvent> combat_events, const bool restoring) {
        std::vector<UnitState> states;
        states.reserve(live.size());
        std::vector<EntityId> switched_off; // TL-29
        for (const auto& unit : live) {
            states.push_back(unit.state);
            if (reveal_service_off(unit, false)) switched_off.push_back(unit.state.entity_id);
        }
        std::sort(switched_off.begin(), switched_off.end());
        const auto field = SensorField::build(setup.players, states, sensors, switched_off, command_ledger.reveal_multipliers, squadrons,
            weather_sight(live)).value();
        std::vector<TacticalInstance> instances;
        instances.reserve(live.size());
        std::vector<JammingEffect> jammers;
        waypoint_queues_present = false;
        for (const auto& unit : live) {
            if (restoring) append_jammers(unit, jammers);
            // WWP-73: staged publication preserves the drawn frame without mutating live caches.
            const auto rotation = banked_rotation(unit.state.rotation, unit.roll).value();
            auto instance = instance_for(unit, math::to_matrix(rotation, unit.state.position).value(), completed_tick);
            instance.visible_to = visible_to(field, fog ? &*fog : nullptr, unit.state.owner, unit.state.position,
                unit.state.type_id, unit.state.rotation);
            if (!reveal_service_off(unit, false))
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
                if (squadron->second.idle_cell) instance.squadron_idle_anchor = idle_hold(squadron->second);
                const auto& flight = squadron->second;
                instance.has_movement_path = flight.mode == SquadronMode::move || flight.approach
                    || (flight.mode == SquadronMode::escort && !flight.idle_cell);
            }
            if (unit.waypoints) waypoint_queues_present |= !unit.waypoints->points.empty();
            instances.push_back(std::move(instance));
        }
        std::vector<SnapshotPredictedPath> paths;
        if (prediction_paths) {
            predicted_path_visits += live.size();
            for (const auto& unit : live) if (flies_plan(unit)) {
                auto path = cached_plan(unit);
                paths.push_back({unit.state.entity_id, {path ? std::move(path) : remember_plan(unit)}});
            }
        }
        if (!restoring && current_snapshot) {
            for (const auto& row : current_snapshot->jammers()) {
                const auto found = std::lower_bound(live.begin(), live.end(), row.owner,
                    [](const auto& unit, const EntityId value) { return unit.state.entity_id < value; });
                if (found != live.end() && found->state.entity_id == row.owner) jammers.push_back(row);
            }
        }
        publish_land_cues(field, instances);
        auto tsw_rows = tsw_views(instances);
        current_snapshot = std::make_shared<const TacticalSnapshot>(completed_tick, snapshot_players,
            std::move(instances), std::move(events), std::move(combat_events), projectiles, outcome,
            std::vector<SpinningCraft>{}, std::vector<SquadronTarget>{}, squadrons, economy_views(ledgers, shares), pad_views(), quits,
            losses, productions, manual_clock_views(), economy_cues, ability_spawns, retreat_views(), garrison_timer_views(), beacons, setup.controllers, std::move(tsw_rows), std::move(paths), scan_debug_use(), land_passenger_views(), land_beam_views(), land_cues, land_ability_runs(),
            SpaceMovementRules{}, SpaceMovementRules{}, land_base_shield_views(live), std::move(jammers),
            TacticalSnapshot::publish_stances(combat, current_snapshot.get()), land_strike_views(live));
    }

void TacticalSession::Impl::append_jammers(const LiveUnit& unit, std::vector<JammingEffect>& rows) const {
    if (!unit.abilities) return;
    const auto& slots = unit.abilities->special.slots;
    for (std::size_t slot = 0; slot < slots.size(); ++slot) {
        if (!slots[slot].jammer_registered) continue;
        const auto* profile = abilities.find(unit.state.type_id);
        if (!profile || slot >= profile->special.size()) continue;
        const auto& handler = profile->special[slot];
        if (handler.kind == SpecialAbilityKind::sensor_jamming)
            rows.push_back({unit.state.entity_id, static_cast<std::uint32_t>(slot), handler.jamming_owner_particle});
    }
}

std::vector<GarrisonTimerView> TacticalSession::Impl::garrison_timer_views() const {
    // WSL-29: bounded player publication copies already committed timers;
    // this changes no service phase, timer admission or canonical state.
    std::vector<GarrisonTimerView> views;
    views.reserve(free_garrisons.size());
    for (const auto& state : free_garrisons)
        views.push_back({state.setup.player, state.setup.delay_frames, state.due_frame});
    return views;
}

std::vector<PadView> TacticalSession::Impl::pad_views() const {
        std::vector<PadView> views;
        views.reserve(pads.size());
        for (const auto& [id, state] : pads) {
            PadView view{id, state};
            if (const auto child = construction.find(state.under_construction); child != construction.end()) view.construction = child->second;
            views.push_back(view);
        }
        return views;
    }

bool TacticalSession::Impl::has_reveal_service(const TypeId type) const {
    const auto found = std::lower_bound(sensors.begin(), sensors.end(), type,
        [](const SensorProfile& sensor, const TypeId id) { return sensor.type_id < id; });
    return found != sensors.end() && found->type_id == type && found->reveals;
}

void TacticalSession::Impl::DisabledReveals::add(const LiveUnit& unit) {
    if (unit.script_view && unit.script_view->reveal_disable_count != 0)
        switched.emplace_back(unit.state.entity_id, unit.script_view->reveal_disable_count);
}

void TacticalSession::Impl::DisabledReveals::close(const std::map<EntityId, ArrivalState>& active_arrivals) {
    std::sort(switched.begin(), switched.end());
    for (const auto& [id, arrival] : active_arrivals) {
        if (arrival.frame >= arrival_reveal_frame) continue;
        // TL-29: a script's "on" took the arrival's own disable: the unit reveals from where it is.
        const auto script = std::lower_bound(switched.begin(), switched.end(), std::pair{id, std::numeric_limits<std::int32_t>::min()});
        if (script != switched.end() && script->first == id && script->second < 0) continue;
        held.push_back({id, arrival.exit});
    }
    const auto arriving = held.size();
    for (const auto& [id, count] : switched) {
        if (count <= 0) continue;
        const auto end = held.begin() + static_cast<std::ptrdiff_t>(arriving);
        const auto found = std::lower_bound(held.begin(), end, id, [](const HeldReveal& entry, const EntityId value) { return entry.id < value; });
        if (found == end || found->id != id) held.push_back({id, {}, true});
    }
    if (held.size() != arriving)
        std::sort(held.begin(), held.end(), [](const HeldReveal& a, const HeldReveal& b) { return a.id < b.id; });
    ids.reserve(held.size());
    for (const auto& entry : held) ids.push_back(entry.id);
}

std::vector<FogRevealer> TacticalSession::Impl::revealers(const SensorField& field, const std::span<const UnitState> units,
    const std::span<const HeldReveal> held) {
        std::vector<FogRevealer> result;
        for (const auto& unit : units) {
            const auto range = field.reveal_range(unit.type_id, unit.owner, unit.entity_id);
            if (!range) continue;
            math::Vec3 position = unit.position;
            const auto at = std::lower_bound(held.begin(), held.end(), unit.entity_id,
                [](const HeldReveal& entry, const EntityId id) { return entry.id < id; });
            const bool switched_off = at != held.end() && at->id == unit.entity_id && at->keep;
            if (at != held.end() && at->id == unit.entity_id && !at->keep) position = at->position;
            result.push_back(FogRevealer{unit.entity_id, unit.owner, position, *range,
                field.dense_multiplier(unit.type_id, unit.entity_id), switched_off});
        }
        return result;
    }

std::uint64_t TacticalSession::Impl::visible_to(const SensorField& field, const FogCells* cells, const PlayerId owner,
    const math::Vec3& position, const TypeId type, const math::Quat rotation) const {
        if (cells == nullptr) {
            return field.visible_to(owner, position);
        }
        const auto team = teams.at(owner);
        // V-21: centre plus corners and edge midpoints of the yaw-oriented hard box.
        std::array<math::Vec3, 9> samples{};
        samples[0] = position;
        std::size_t sample_count = 1;
        const auto* profile = field.profile(type);
        if (profile != nullptr && profile->multisample) {
            const auto yaw = yaw_degrees(rotation);
            const auto level = yaw ? yaw_rotation(yaw.value()) : core::Result<math::Quat>::success(math::identity_quat());
            const auto frame = math::to_matrix(level ? level.value() : math::identity_quat(), position);
            if (frame) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                if (x == 0 && y == 0) continue;
                const auto sx = math::add(profile->box_offset.x,
                    math::Fixed::from_raw(x * profile->half_extents.x.raw()));
                const auto sy = math::add(profile->box_offset.y,
                    math::Fixed::from_raw(y * profile->half_extents.y.raw()));
                if (!sx || !sy) continue;
                const auto point = math::transform_point(frame.value(), {sx.value(), sy.value(), math::Fixed{}});
                if (point) samples[sample_count++] = point.value();
            }
        }
        std::uint64_t mask = 0;
        for (std::size_t index = 0; index < setup.players.size(); ++index) {
            if (setup.players[index].team_id == team
                || cells->revealed(index, std::span<const math::Vec3>{samples.data(), sample_count})) {
                mask |= std::uint64_t{1} << index;
            }
        }
        return mask;
    }

TacticalInstance TacticalSession::Impl::instance_for(const LiveUnit& unit, const math::Mat3x4& transform,
    const std::uint64_t now, const std::map<EntityId, SpecialWeaponState>* staged_special) const {
        TacticalInstance instance{unit.state.entity_id, unit.state.type_id, unit.state.owner,
            teams.at(unit.state.owner), transform, 0, {}, {}, {}};
        instance.contained = unit.state.contained;
        instance.controller_seat = unit.state.controller_seat;
        instance.control = unit.state.control;
        if (unit.script_view) {
            instance.script_hidden = unit.script_view->hidden;
            instance.script_unselectable = unit.script_view->unselectable;
            instance.script_ai_excluded = unit.script_view->ai_excluded;
            instance.script_identity = unit.script_view->identity;
        }
        if (land) {
            const auto found = std::lower_bound(sensors.begin(), sensors.end(), unit.state.type_id,
                [](const SensorProfile& row, const TypeId type) { return row.type_id < type; });
            instance.hide_when_fogged = found != sensors.end() && found->type_id == unit.state.type_id
                && found->hide_when_fogged;
            instance.unloading = land->unloading(unit.state.entity_id);
        }
        if (unit.durability) {
            instance.durability = durability_status(*health_profile(unit), durability, *unit.durability);
            if (land && instance.durability->shields && land->shield_stowed(unit.state)) {
                instance.durability->shields_online = false;
                instance.durability->shields.reset();
                instance.durability->max_shields.reset();
            }
        }
        if (unit.waypoints) {
            instance.waypoint_points.reserve(unit.waypoints->points.size());
            for (const auto& point : unit.waypoints->points)
                instance.waypoint_points.push_back({point.move.destination, point.repeat});
        }
        instance.abilities = ability_statuses(unit, now);
        instance.automatic_special_ability = automatic_special_ability(unit);
        // WU-37: birth marks survive ownership changes and loss of original members.
        // Replenishment does not propagate a mark from craft to team or team to craft.
        instance.garrison_unit = unit.garrison_unit;
        if (const auto carrier = launch_carriers.find(unit.state.entity_id); carrier != launch_carriers.end())
            instance.launched_by = carrier->second;
        if (const auto team = minds.find(unit.state.entity_id); team != minds.end()) {
            instance.garrison_unit = team->second.garrison_unit;
            // The bay's own link follows a station upgrade and survives a save.
            if (team->second.spawner != invalid_entity_id) instance.launched_by = team->second.spawner;
        }
        // LC-104/105, WU-37: the members of a land free garrison (the starting forces and their refills) are garrison units.
        // Read from the registration, so canonical state is unchanged.
        if (land) for (const auto& garrison : free_garrisons)
            instance.garrison_unit = instance.garrison_unit
                || std::binary_search(garrison.registered.begin(), garrison.registered.end(), unit.state.entity_id);
        detail::CombatUnit targeting;
        targeting.type_id = unit.state.type_id;
        targeting.profile = combat.find(unit.state.type_id);
        targeting.footprint = combat.footprint(unit.state.type_id);
        instance.category_bits = targeting.profile ? targeting.profile->category_bits : 0;
        instance.target_stealth = targeting.profile && targeting.profile->target_stealth;
        instance.soft_radius = detail::target_soft_radius(&motion, targeting);
        const auto& special_states = staged_special ? *staged_special : special_weapons;
        if (const auto found = special_states.find(unit.state.entity_id); found != special_states.end()) {
            const auto* profile = combat.find(unit.state.type_id);
            if (profile && profile->planetary_weapon) {
                const auto& special = *profile->planetary_weapon;
                const auto& state = found->second;
                auto readiness = math::Fixed::from_raw(math::Fixed::scale);
                if (now < state.recharge_until && state.recharge_until > state.recharge_started) {
                    const auto elapsed = now > state.recharge_started ? now - state.recharge_started : 0;
                    readiness = math::Fixed::from_raw(static_cast<std::int64_t>(
                        elapsed * math::Fixed::scale / (state.recharge_until - state.recharge_started)));
                }
                instance.planetary_weapon = TacticalInstance::PlanetaryWeaponView{
                    special.index, special.target_action, special.valid_targets, state, readiness};
            }
        }
        instance.has_movement_path = (unit.motion && unit.motion->kind == MotionKind::path)
            || (land && session_detail::land_flyer_under_way(*land, unit.state.entity_id, unit.state.type_id));
        if (unit.combat) instance.presentation_attack_target = unit.combat->attack_target;
        if (unit.motion && motion.find(unit.state.type_id)) instance.locomotor_speed_per_frame = unit.speed;
        instance.in_tractor_beam = unit.in_tractor_beam;
        instance.unpowered = unit.unpowered;
        if (unit.abilities) {
            instance.stealth_on = unit.abilities->stealth_on;
            instance.stun_revealed = land && (land->stun_reveals.contains(unit.state.entity_id)
                || land->quick_reveals.contains(unit.state.entity_id));
            instance.stealth_invisible = stealth_invisible(*unit.abilities, now, abilities.find(unit.state.type_id));
            if (const auto* profile = abilities.find(unit.state.type_id)) {
                if (const auto rocket = ability_slot(*profile, AbilityKind::rocket_attack))
                    instance.rocket_attack = unit.abilities->slots[*rocket].active;
            }
        }
        instance.in_asteroid_field = unit.asteroid_contact.has_value();
        instance.in_nebula = unit.nebula && unit.nebula->present;
        instance.corrupt = unit.corrupt;
        instance.in_ion_storm = durability.damage && unit.durability && in_ion_storm(*durability.damage, *unit.durability, now);
        if (instance.in_ion_storm && instance.durability) instance.durability->shields_online = false;
        if (unit.combat) {
            const auto* profile = combat.find(unit.state.type_id);
            for (std::size_t index = 0; index < unit.combat->weapons.size(); ++index) {
                const auto& weapon = unit.combat->weapons[index];
                if (weapon.turret) {
                    instance.object_turret = weapon.turret;
                    if (profile && profile->weapons[index].object_turret) {
                        const auto& turret = *profile->weapons[index].object_turret;
                        instance.object_turret_xy_only = turret.xy_only;
                        instance.object_turret_barrel = turret.barrel;
                    }
                }
                if (!weapon.manual || profile == nullptr) continue;
                const auto& gun = profile->weapons[index];
                const auto admission = manual_admission_profiles.find({unit.state.type_id, gun.hardpoint});
                if (admission == manual_admission_profiles.end()) continue;
                bool available = gun.fires_in_mode(instance.rocket_attack);
                if (available && instance.durability) {
                    const auto& parts = instance.durability->hardpoints;
                    available = gun.hardpoint < parts.size()
                        ? parts[gun.hardpoint].role == HardpointRole::weapon && parts[gun.hardpoint].enabled
                        : setup.domain == BattleDomain::land && parts.empty() && !gun.requires_manual_target && gun.manual_turret;
                }
                const auto& manual = *weapon.manual;
                auto& views = gun.requires_manual_target ? instance.manual_weapons : instance.hardpoint_turrets;
                views.push_back({gun.hardpoint, manual.target,
                    manual.requesting_player, manual.assigned_frame, manual.yaw, manual.pitch,
                    weapon.countdown, weapon.pulses_left, available, admission->second});
            }
        }
        if (ion_stunned(unit.ion_stun, now)) {
            instance.ion_stun_frames = static_cast<std::uint32_t>(unit.ion_stun->end_frame - now);
        }
        return instance;
    }

void TacticalSession::Impl::append_canonical_unit(std::vector<std::uint8_t>& bytes, const LiveUnit& unit) const {
    detail::append_unit_record(bytes, unit.state);
    detail::append_order(bytes, unit.state.order);
    // Controller bytes share the existing partitioned per-unit encoder.
    if (setup.controllers) {
        sim::detail::append_u32(bytes, unit.state.controller_seat.value);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(unit.state.control));
        sim::detail::append_u32(bytes, unit.abilities ? unit.abilities->pending_buzz_controller.value : 0U);
    }
    if (unit.state.barrage_source != invalid_entity_id) {
        bytes.insert(bytes.end(), {'B', 'P', 'R', 'X'});
        sim::detail::append_u64(bytes, unit.state.barrage_source);
    }
    // A durable unit appends its health; any other unit encodes exactly as before #72.
    if (unit.durability) {
        append_fixed(bytes, unit.durability->hull);
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(unit.durability->hardpoints.size()));
        sim::detail::append_u32(bytes, 0);
        for (const auto health : unit.durability->hardpoints) {
            append_fixed(bytes, health);
        }
        // With damage rules (#74): the shield and the depletion and last-hit frames; since
        // #361 the energy pool and the next shield and energy recharge frames.
        if (durability.damage) {
            append_fixed(bytes, unit.durability->shields);
            for (const auto& frame : {unit.durability->depleted_frame, unit.durability->last_hit_frame}) {
                sim::detail::append_u32(bytes, frame ? 1U : 0U);
                sim::detail::append_u64(bytes, frame.value_or(0));
            }
            append_fixed(bytes, unit.durability->energy);
            sim::detail::append_u64(bytes, unit.durability->next_shield_frame);
            sim::detail::append_u64(bytes, unit.durability->next_energy_frame);
        }
    }
    // A unit with a motion profile (#70) then appends its motion record, and with
    // avoidance rules (#71) its plan's nodes.
    if (unit.motion) {
        append_motion(bytes, *unit.motion);
        if (motion.avoidance) {
            append_nodes(bytes, *unit.motion);
        }
    }
    // A unit with a combat profile (#73) then appends its combat record.
    if (unit.combat) {
        detail::append_combat(bytes, *unit.combat);
    }
}

namespace {
// Walk a map once to retain fixed-range boundaries, without copying any record.
template <typename Map>
auto canonical_map_ranges(const Map& values) {
    std::array<typename Map::const_iterator, tick_partition_count + 1> ranges;
    auto next = values.begin();
    for (std::size_t partition = 0; partition < tick_partition_count; ++partition) {
        ranges[partition] = next;
        const auto range = partition_range(partition, values.size());
        std::advance(next, static_cast<typename Map::difference_type>(range.end - range.begin));
    }
    ranges.back() = next;
    return ranges;
}
} // namespace

std::vector<std::uint8_t> TacticalSession::Impl::canonical_bytes(const PartitionExecutor& executor) const {
    auto& scratch = canonical_scratch;
    auto& order = scratch.order;
    auto& units = scratch.units;
    {
        core::tick_profile::Scope record_profile_scope("serial.tactical.finish.records");
        order.assign(handles.begin(), handles.end());
        units.resize(order.size());
    }
    // Land sessions retain land->unit_parts; space sessions reuse canonical_scratch.unit_parts.
    auto& encoded_units = land ? land->unit_parts : scratch.unit_parts;
    std::array<CanonicalCounts, tick_partition_count> sparse_counts;
    CanonicalEncoding encoding;
    encoding.crafts = std::move(scratch.crafts);
    encoding.minds = std::move(scratch.minds);
    encoding.projectiles = std::move(scratch.projectiles);
    encoding.abilities = std::move(scratch.abilities);
    encoding.trees = std::move(scratch.trees);
    encoding.projectile_trees = std::move(scratch.projectile_trees);
    const auto restore_scratch = [&] {
        scratch.crafts = std::move(encoding.crafts);
        scratch.minds = std::move(encoding.minds);
        scratch.projectiles = std::move(encoding.projectiles);
        scratch.abilities = std::move(encoding.abilities);
        scratch.trees = std::move(encoding.trees);
        scratch.projectile_trees = std::move(encoding.projectile_trees);
    };
    auto& craft_parts = encoding.crafts;
    auto& mind_parts = encoding.minds;
    auto& projectile_parts = encoding.projectiles;
    auto& ability_parts = encoding.abilities;
    const auto craft_ranges = canonical_map_ranges(crafts);
    const auto mind_ranges = canonical_map_ranges(minds);
    const auto tree_ranges = canonical_map_ranges(collection.state_trees());
    const auto projectile_tree_ranges = canonical_map_ranges(projectile_collection.state_trees());
    auto& tree_parts = encoding.trees;
    auto& projectile_tree_parts = encoding.projectile_trees;
    // The registry is frozen after the ordered commit. Each fixed range owns its
    // copied records and byte buffer; only pointer metadata is gathered serially.
    const auto prepared = executor.execute_phase("canonical-records", tick_partition_count,
        [&](const std::size_t partition) {
            const auto range = partition_range(partition, units.size());
            auto& bytes = encoded_units[partition];
            bytes.clear();
            craft_parts[partition].clear();
            mind_parts[partition].clear();
            projectile_parts[partition].clear();
            ability_parts[partition].clear();
            tree_parts[partition].clear();
            projectile_tree_parts[partition].clear();
            bytes.reserve((range.end - range.begin) * (detail::unit_record_size + detail::order_record_size));
            for (auto index = range.begin; index < range.end; ++index) {
                // Includes component copying and encoding; never a simulation input.
                core::tick_profile::JobScope canonical_job("job.canonical-unit", 0);
                units[index] = live_at(order[index].first, order[index].second, &units[index]);
                canonical_job.identify(units[index].state.entity_id, units[index].state.type_id);
                append_canonical_unit(bytes, units[index]);
                sparse_counts[partition].add(units[index]);
                if (units[index].abilities) {
                    sim::detail::append_u64(ability_parts[partition], units[index].state.entity_id);
                    append_abilities(ability_parts[partition], *units[index].abilities);
                }
            }
            if (land) encode_land_partition(partition);
            for (auto it = craft_ranges[partition]; it != craft_ranges[partition + 1]; ++it)
                append_craft(craft_parts[partition], it->first, it->second);
            for (auto it = mind_ranges[partition]; it != mind_ranges[partition + 1]; ++it)
                append_squadron_state(mind_parts[partition], it->second);
            if (durability.damage) {
                const auto projectiles_range = partition_range(partition, projectiles.size());
                for (auto index = projectiles_range.begin; index < projectiles_range.end; ++index)
                    detail::append_projectile(projectile_parts[partition], projectiles[index]);
            }
            const auto encode_trees = [&](const auto& ranges, auto& parts) {
                for (auto it = ranges[partition]; it != ranges[partition + 1]; ++it) {
                    sim::detail::append_u64(parts[partition], it->first);
                    it->second->append_state(parts[partition]);
                }
            };
            if (!collection.empty()) encode_trees(tree_ranges, tree_parts);
            if (projectile_collection.has_history()) encode_trees(projectile_tree_ranges, projectile_tree_parts);
        });
    // This phase only accelerates publication of an already committed tick. A
    // failed read-only worker pass must not leave that tick without its hash and
    // snapshot; discard its partial buffers and use the existing serial encoder.
    if (!prepared) {
        restore_scratch();
        return canonical_bytes();
    }
    for (const auto& part : sparse_counts) encoding.counts.add(part);
    auto out = canonical_bytes(units, encoded_units, &encoding);
    restore_scratch();
    return out;
}

std::vector<std::uint8_t> TacticalSession::Impl::canonical_bytes() const {
        const auto units = [&] {
            core::tick_profile::Scope record_profile_scope("serial.tactical.finish.records");
            return sorted_live();
        }();
        return canonical_bytes(units, {});
    }

std::vector<std::uint8_t> TacticalSession::Impl::canonical_bytes(const std::span<const LiveUnit> units,
    const std::span<const std::vector<std::uint8_t>> encoded_units,
    const CanonicalEncoding* encoding) const {
        core::tick_profile::Scope encoding_profile_scope("serial.tactical.finish.encoding");
        std::vector<std::uint8_t> bytes;
        auto capacity = std::size_t{120} + setup.players.size() * detail::player_record_size;
        if (encoded_units.empty()) capacity += units.size() * (detail::unit_record_size + detail::order_record_size);
        else for (const auto& part : encoded_units) capacity += part.size();
        if (encoding) for (const auto buffers : {&encoding->crafts, &encoding->minds, &encoding->projectiles,
                &encoding->abilities, &encoding->trees, &encoding->projectile_trees})
            for (const auto& part : *buffers) capacity += part.size();
        if (land) capacity += land->canonical_size_hint;
        bytes.reserve(capacity);
        bytes.insert(bytes.end(), state_magic.begin(), state_magic.end());
        sim::detail::append_u32(bytes, tactical_state_encoding_version);
        sim::detail::append_u32(bytes, tactical_rules_version);
        sim::detail::append_u32(bytes, 1);
        sim::detail::append_u32(bytes, math::Fixed::fractional_bits);
        sim::detail::append_u32(bytes, tick_numerator);
        sim::detail::append_u32(bytes, tick_denominator);
        sim::detail::append_u64(bytes, completed_tick);
        sim::detail::append_u64(bytes, next_id);
        sim::detail::append_u64(bytes, rng_state);
        if (retreat) {
            bytes.insert(bytes.end(), {'R', 'T', 'R', 'T'});
            const auto encoded = encode_retreat_state(retreat_state);
            sim::detail::append_u64(bytes, encoded.size()); bytes.insert(bytes.end(), encoded.begin(), encoded.end());
            sim::detail::append_u32(bytes, midbattle_solve.value_or(0));
        }
        bytes.insert(bytes.end(), setup.content_identity.begin(), setup.content_identity.end());
        sim::detail::append_u64(bytes, setup.players.size());
        for (const auto& player : setup.players) {
            detail::append_player(bytes, player);
        }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.units"); append_canonical_units_state(bytes, units, encoded_units); }
        const auto* counts = encoding ? &encoding->counts : nullptr;
        const auto parts = [encoding](auto member) -> std::span<const std::vector<std::uint8_t>> {
            if (!encoding) return {};
            return encoding->*member;
        };
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.garrison_enabled"); append_canonical_garrison_enabled_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.named_locks"); append_canonical_named_locks_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.special_weapons"); append_canonical_special_weapons_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.garrisons"); append_canonical_garrisons_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.manual_weapons"); append_canonical_manual_weapons_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.turrets"); append_canonical_turrets_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.squadrons"); append_canonical_squadrons_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.fog"); append_canonical_fog_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.tracking"); append_canonical_tracking_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.roll"); append_canonical_roll_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.projectiles"); append_canonical_projectiles_state(bytes, parts(&CanonicalEncoding::projectiles)); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.blast_damage"); append_canonical_blast_damage_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.formation"); append_canonical_formation_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.approach"); append_canonical_approach_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.sightings"); append_canonical_sightings_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.garrison_marks"); append_canonical_garrison_marks_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.script_invulnerable"); append_canonical_script_invulnerable_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.hold_fire"); append_canonical_hold_fire_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.suspended_locomotor"); append_canonical_suspended_locomotor_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.script_view"); append_canonical_script_view_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.craft"); append_canonical_craft_state(bytes, parts(&CanonicalEncoding::crafts)); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.squadron_orders"); append_canonical_squadron_orders_state(bytes, parts(&CanonicalEncoding::minds)); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.attack_paths"); append_canonical_attack_paths_state(bytes); }
        append_canonical_squadron_group_orders_state(bytes);
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.hangars"); append_canonical_hangars_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.collection"); append_canonical_collection_state(bytes, parts(&CanonicalEncoding::trees)); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.projectile_collection"); append_canonical_projectile_collection_state(bytes, parts(&CanonicalEncoding::projectile_trees)); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.economy"); append_canonical_economy_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.arrivals"); append_canonical_arrivals_state(bytes); }
        append_canonical_pending_creations_state(bytes);
        append_canonical_departures_state(bytes);
        append_canonical_sensor_jams_state(bytes);
        append_canonical_beaten_state(bytes);
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.pads"); append_canonical_pads_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.population"); append_canonical_population_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.arrival_defence"); append_canonical_arrival_defence_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.upgrades"); append_canonical_upgrades_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.level_up"); append_canonical_level_up_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.income"); append_canonical_income_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.outcome"); append_canonical_outcome_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.abilities"); append_canonical_abilities_state(bytes, units, counts, parts(&CanonicalEncoding::abilities)); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.stealth"); append_canonical_stealth_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.stealth_end"); append_canonical_stealth_end_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.self_destruct"); append_canonical_self_destruct_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.mc30"); append_canonical_mc30_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.ion_stuns"); append_canonical_ion_stuns_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.hazard_moves"); append_canonical_hazard_moves_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.final_facing"); append_canonical_final_facing_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.attack_detour"); append_canonical_attack_detour_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.deploy_pose"); append_canonical_deploy_pose_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.asteroids"); append_canonical_asteroids_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.engine_disable"); append_canonical_engine_disable_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.nebula"); append_canonical_nebula_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.storms"); append_canonical_storms_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.damage_tracking"); append_canonical_damage_tracking_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.attacker_damage"); append_canonical_attacker_damage_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.command_bonuses"); append_canonical_command_bonuses_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.heroes"); append_canonical_heroes_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.projectile_defence"); append_canonical_projectile_defence_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.special_abilities"); append_canonical_special_abilities_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.concentrate"); append_canonical_concentrate_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.ability_spawns"); append_canonical_ability_spawns_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.buzz_requests"); append_canonical_buzz_requests_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.buzz_droids"); append_canonical_buzz_droids_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.spins"); append_canonical_spins_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.departure"); append_canonical_departure_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.quits"); append_canonical_quits_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.pool_tokens"); append_canonical_pool_tokens_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.queue_identities"); append_canonical_queue_identities_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.cinematic_seats"); append_canonical_cinematic_seats_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.campaign"); append_canonical_campaign_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.corruption"); append_canonical_corruption_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.charged_blast"); append_canonical_charged_blast_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.waypoints"); append_canonical_waypoints_state(bytes, units, counts); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.beacons"); append_canonical_beacons_state(bytes); }
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.tsw"); append_canonical_tsw_state(bytes); }
        if (movement_rules != initial_movement) {
            checkpoint_detail::Writer rules;
            rules.parking_sides = !circle_layout;
            rules(movement_rules);
            sim::detail::append_u32(bytes, 0x4c55524dU); // MRUL
            bytes.insert(bytes.end(), rules.bytes.begin(), rules.bytes.end());
        }
        if (initial_movement.parking_room) {
            sim::detail::append_u32(bytes, 0x50524746U); // FGRP
            if (!circle_layout) sim::detail::append_i64(bytes, initial_movement.sides.raw());
        }
        append_canonical_story_state(bytes);
        { core::tick_profile::Scope section_scope("serial.tactical.finish.section.order_history"); append_canonical_order_history_state(bytes, units, counts); }
        if (land) {
            core::tick_profile::Scope section_scope("serial.tactical.finish.section.land");
            const auto state = land_bytes(encoding != nullptr);
            bytes.insert(bytes.end(), state.begin(), state.end());
        }
        if (setup.controllers) {
            core::tick_profile::Scope section_scope("serial.tactical.finish.section.controllers");
            sim::detail::append_u32(bytes, 0x4c525443U); // CTRL optional state domain
            detail::append_controller_policy(bytes, *setup.controllers, 4);
            sim::detail::append_u64(bytes, ledgers.size());
            for (const auto& ledger : ledgers) {
                sim::detail::append_u32(bytes, ledger.player);
                for (const auto& queue : ledger.queues) {
                    sim::detail::append_u64(bytes, queue.size());
                    for (const auto& entry : queue) {
                        sim::detail::append_u64(bytes, entry.entry_id);
                        sim::detail::append_u32(bytes, entry.controller_seat.value);
                    }
                }
                sim::detail::append_u64(bytes, ledger.pool_controllers.size());
                for (const auto& [token, seat] : ledger.pool_controllers) {
                    sim::detail::append_u64(bytes, token);
                    sim::detail::append_u32(bytes, seat.value);
                }
            }
            sim::detail::append_u64(bytes, respawns.size());
            for (const auto& [due, batch] : respawns) {
                sim::detail::append_u64(bytes, due);
                sim::detail::append_u64(bytes, batch.objects.size());
                for (const auto& request : batch.objects) sim::detail::append_u32(bytes, request.controller_seat.value);
            }
            sim::detail::append_u64(bytes, spawners.size());
            for (const auto& [id, spawner] : spawners) {
                sim::detail::append_u64(bytes, id);
                sim::detail::append_u64(bytes, spawner.controller_output_ordinal);
            }
        }
        return bytes;
    }

} // namespace eawr::sim::tactical
