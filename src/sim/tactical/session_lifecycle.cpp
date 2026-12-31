#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/sim/match_identity.hpp"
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
// Builder and direct inputs may arrive at different normalization stages.
bool campaign_accounts_match(const std::vector<EconomyPlayer>& authored, const EconomyRules& economy) {
    EconomyRules setup_accounts;
    setup_accounts.players = authored;
    EconomyRules bound_accounts;
    bound_accounts.players = economy.players;
    core::LoadNoteBuffer ignored;
    normalize_economy(setup_accounts, ignored);
    normalize_economy(bound_accounts, ignored);
    return setup_accounts.players == bound_accounts.players;
}
} // namespace

namespace session_detail {

[[nodiscard]] std::string command_context(const CommandKey& key) {
    return "command (tick " + std::to_string(key.tick) + ", player " + std::to_string(key.player_id)
        + ", sequence " + std::to_string(key.sequence) + ")";
}

} // namespace session_detail

const SpaceMovementRules& TacticalSession::space_movement_rules() const noexcept { return impl_->movement_rules; }
const SpaceMovementRules& TacticalSession::initial_space_movement_rules() const noexcept { return impl_->initial_movement; }

// Only the session's derived boxes change. The input table and range fallbacks keep the authored dimensions.
void session_detail::SessionStoreRules::apply_movement_rules(const SpaceMovementRules& rules) {
    if (rules.route_box != movement_rules.route_box) {
        const auto mode = static_cast<std::size_t>(rules.route_box);
        for (auto& sensor : sensors) {
            if (const auto found = motion.route_boxes.find(sensor.type_id); found != motion.route_boxes.end()) {
                const auto original = initial_sensor_boxes.try_emplace(sensor.type_id, sensor.half_extents).first;
                sensor.half_extents = rules.route_box == SpaceRouteBox::file ? original->second : found->second[mode];
            }
        }
        for (auto& craft : motion.squadrons.craft)
            if (const auto found = motion.route_boxes.find(craft.type_id); found != motion.route_boxes.end())
                craft.arrival_extents = found->second[mode];
    }
    movement_rules = rules;
    for (auto& box : motion.footprints) {
        if (const auto found = motion.route_boxes.find(box.type_id); found != motion.route_boxes.end()) {
            const auto& choices = found->second;
            if (rules.route_box != SpaceRouteBox::file) motion.original_extents.try_emplace(box.type_id, choices[1]);
            const auto& resolved = choices[static_cast<std::size_t>(rules.route_box)];
            box.x_extent = resolved.x;
            box.y_extent = resolved.y;
        }
        box.parking_room = {};
        box.parking_side = {};
        if (!rules.parking_room || box.obstacle || !dynamic_layer_index(box.layer)) continue;
        motion_detail::Calc calc;
        auto room = calc.mul(calc.length(box.x_extent, box.y_extent), rules.parking_hull_factor);
        if (const auto* profile = motion.find(box.type_id); profile && rules.parking_turning_factor.raw() > 0
            && profile->rate_of_turn.raw() > 0) {
            const auto turn = calc.div(calc.mul(profile->max_speed, motion_detail::whole(360)),
                calc.mul(profile->rate_of_turn, motion_detail::two_pi));
            room = calc.add(room, calc.mul(turn, rules.parking_turning_factor));
        }
        box.parking_room = std::min(motion_detail::whole(max_motion_coordinate), std::max(room, box.hull_sweep));
        box.parking_side = std::min(box.parking_room, std::max(box.hull_side, calc.mul(box.parking_room, rules.sides)));
    }
}

void session_detail::SessionStoreRules::bind_parking(const std::optional<std::uint64_t> transition) {
    parking_transition = transition;
    circle_layout = setup.circle_parking || transition.has_value();
    if (circle_layout) {
        initial_movement.sides = math::Fixed::from_raw(math::Fixed::scale);
        apply_movement_rules(initial_movement);
    }
}

TacticalSession::Impl::Impl(const TacticalSetup& source, const std::span<const SensorProfile> sensor_table, const DurabilityTable& table,
    const MotionTable& motion_table, const std::optional<FogRules>& fog_rules, const CombatTable& combat_table,
    const VictoryRules& victory_rules, const AbilityTable& ability_table, const EconomyRules& economy_rules,
    const MapBox& box, const LandSessionContent* land_content)
    : SessionStoreRules(source, sensor_table, table, motion_table, combat_table, victory_rules,
          ability_table, economy_rules, box),
      SessionStoreSquadronRoster(source), SessionStoreCommands(source) {
        const bool enabled = source.space_fleet_grouping && source.domain == BattleDomain::space;
        initial_movement.parking_room = initial_movement.keep_formation = initial_movement.no_group_dodging = enabled;
        initial_movement.formation_turns = initial_movement.arrive_together = initial_movement.slow_only_while_turning = enabled;
        if (motion.avoidance) {
            initial_movement.parking_hull_factor = motion.avoidance->occupation_radius;
            if (!enabled) initial_movement.parking_turning_factor = motion.avoidance->wait_speed;
        }
        apply_movement_rules(initial_movement);
        if (source.circle_parking) bind_parking(std::nullopt);
        combat.script_stances.clear();
        if (source.campaign) {
            // The recording owns these rows, including the legacy empty (team-only) case.
            combat.campaign_relations = source.campaign->relations;
            TacticalReplay recording; recording.setup = source;
            const auto encoded = write_replay(recording);
            if (!encoded) initialization_error = encoded.error();
            else campaign_binding = core::sha256(encoded.value());
        }
        for (const auto& entry : durability.difficulty) {
            if (auto bound = bind_profiles(entry); !bound) { initialization_error = bound.error(); break; }
        }
        for (const auto& profile : combat.profiles) for (const auto& weapon : profile.weapons) {
            if (!weapon.requires_manual_target && !weapon.manual_turret_required) continue;
            // Land's automatic turret slots identify mounts on the hull, with no damageable parts.
            const auto* health = durability.find(profile.type_id);
            const bool hull_mount = source.domain == BattleDomain::land && !weapon.requires_manual_target
                && health && health->hardpoints.empty();
            if (weapon.hardpoint == object_weapon || (health && !hull_mount && weapon.hardpoint >= health->hardpoints.size())) {
                initialization_error = detail::diagnostic(diagnostic_codes::invalid_setup,
                    "manual weapon or turret has no matching hardpoint");
                return;
            }
            manual_admission_profiles.emplace(
                std::pair{profile.type_id, weapon.hardpoint}, std::make_shared<const WeaponProfile>(weapon));
        }
        // WPR-55: content-indexed counters and bonus profiles; storage is reused by every phase.
        std::vector<TypeId> types;
        // SAE-02: perceptions also count starting structures and completed pad children.
        for (const auto& unit : source.units) {
            types.push_back(unit.type_id);
            if (unit.purchase_type != 0) types.push_back(unit.purchase_type);
        }
        if (source.campaign) for (const auto& reserve : source.campaign->reserves) {
            types.push_back(reserve.type);
            if (reserve.purchase_type != 0) types.push_back(reserve.purchase_type);
            const auto* hero = economy.hero(reserve.type);
            const auto deployed = hero ? hero->deployed : reserve.type;
            types.push_back(deployed);
            if (const auto* squadron = motion.squadrons.find_squadron(deployed))
                types.insert(types.end(), squadron->members.begin(), squadron->members.end());
        }
        for (const auto& child : economy.pads.construction) {
            types.push_back(child.type);
            types.push_back(child.constructed);
        }
        // Mobile-only offers need the same ownership slots, without a station menu.
        if (land_content) for (const auto& entry : land_content->builder_sellers) {
            for (const auto& offer : entry.second.offers) {
                types.push_back(offer.product.type);
                types.push_back(offer.product.constructed);
                const auto& required = offer.requirements.prerequisites;
                types.insert(types.end(), required.begin(), required.end());
            }
        }
        for (const auto& menu : economy.menus) {
            types.push_back(menu.station);
            for (const auto& option : menu.options) {
                types.push_back(option.type);
                types.insert(types.end(), option.requirements.prerequisites.begin(), option.requirements.prerequisites.end());
            }
        }
        for (const auto& upgrade : economy.upgrades) for (const auto& bonus : upgrade.bonuses) {
            types.insert(types.end(), bonus.applicable.begin(), bonus.applicable.end());
            bonus_categories.push_back(bonus.stacking_category);
        }
        for (const auto& source_profile : economy.command_bonuses) {
            types.push_back(source_profile.type);
            types.insert(types.end(), source_profile.bonus.applicable.begin(), source_profile.bonus.applicable.end());
            bonus_categories.push_back(source_profile.bonus.stacking_category);
        }
        for (const auto& profile : abilities.profiles) for (const auto& special : profile.special) {
            if (special.kind == SpecialAbilityKind::leech_shields) bonus_categories.push_back(0);
            if (special.kind == SpecialAbilityKind::concentrate_fire || special.kind == SpecialAbilityKind::tractor_beam)
                bonus_categories.push_back(special.concentrate_stacking_category);
        }
        for (const auto& profile : combat.profiles) for (const auto& weapon : profile.weapons)
            for (const auto* shot : {&weapon.shot, &weapon.ability_shot, &weapon.barrage_shot, &weapon.maximum_firepower_shot})
                if (*shot && (*shot)->combat_mod.enabled) bonus_categories.push_back((*shot)->combat_mod.key);
        std::sort(types.begin(), types.end());
        for (const auto& profile : abilities.profiles) for (const auto& ability : profile.abilities)
            if (ability.spawned && ability.spawned->weaken.on_detonation) bonus_categories.push_back(0);
        types.erase(std::unique(types.begin(), types.end()), types.end());
        std::sort(bonus_categories.begin(), bonus_categories.end());
        bonus_categories.erase(std::unique(bonus_categories.begin(), bonus_categories.end()), bonus_categories.end());
        for (const auto& player : source.players) for (const auto type : types) ownership_keys.emplace_back(player.player_id, type);
        std::sort(ownership_keys.begin(), ownership_keys.end());
        ownership_counts.resize(ownership_keys.size());
        committed_ownership_counts.resize(ownership_keys.size());
        bonus_profiles.resize(ownership_keys.size());
        committed_bonus_profiles.resize(ownership_keys.size());
        bonus_parts.resize(tick_partition_count * bonus_categories.size());
        income_category_parts = initial_income_categories(economy, tick_partition_count);
        std::vector<const CampaignReserve*> ordered_reserves;
        if (source.campaign) {
            if (source.campaign->reserve_order.empty()) {
                for (const auto& reserve : source.campaign->reserves) ordered_reserves.push_back(&reserve);
            } else for (const auto id : source.campaign->reserve_order) {
                const auto reserve = std::lower_bound(source.campaign->reserves.begin(), source.campaign->reserves.end(), id,
                    [](const auto& row, EntityId key) { return row.id < key; });
                ordered_reserves.push_back(&*reserve); // validate_setup proved a complete permutation
            }
        }
        for (const auto& player : economy.players) {
            PlayerEconomy ledger;
            ledger.player = player.player;
            ledger.credits = player.credits;
            ledger.tech_level = player.start_tech;
            if (source.campaign) {
                for (const auto* reserve : ordered_reserves) if (reserve->owner == player.player) {
                    ledger.pool.push_back(reserve->type);
                    ledger.pool_tokens.push_back(reserve->id);
                    ledger.next_pool_token = std::max(ledger.next_pool_token, reserve->id + 1);
                }
            }
            ledgers.push_back(std::move(ledger));
        }
        for (const auto& player : source.players) {
            teams.emplace(player.player_id, player.team_id);
            const bool neutral = (!economy.pads.capture.empty() && player.player_id == economy.pads.neutral)
                || std::binary_search(combat.pad_neutral_factions.begin(), combat.pad_neutral_factions.end(), player.faction_id);
            snapshot_players.push_back(SnapshotPlayer{player.player_id, player.team_id, neutral});
        }
        for (const auto& unit : source.units) {
            add_starbase(unit);
            if (economy.pads.point(unit.type_id) != nullptr) pads.emplace(unit.entity_id, PadState{unit.owner});
            // #530 PU-02: the stations whose stream pays from creation, in unit order.
            if (!economy.empty() && economy.earner_stream(unit.type_id) != nullptr) earners.emplace_back(unit.entity_id, unit.owner);
        }
        // WGT-84: before any script or service reads a pad. Neither the pad's owner nor the child's changes.
        if (source.campaign && land_content == nullptr)
            for (const auto& link : standing_pad_children(economy.pads, source.units)) pads.at(link.pad).constructed = link.child;
        if (source.units.empty()) {
            next_id = 1;
        } else if (source.units.back().entity_id == std::numeric_limits<EntityId>::max()) {
            next_id = invalid_entity_id;
        } else {
            next_id = source.units.back().entity_id + 1;
        }
        std::vector<LiveUnit> live;
        if (source.first_free_entity_id) next_id = *source.first_free_entity_id;
        if (source.campaign) for (const auto id : source.campaign->population_registered) {
            const auto unit = std::find_if(source.units.begin(), source.units.end(), [id](const auto& row) { return row.entity_id == id; });
            const auto population = population_of(unit->purchase_type != 0 ? unit->purchase_type : unit->type_id);
            const auto squadron = std::find_if(source.squadrons.begin(), source.squadrons.end(), [id](const auto& row) { return row.container == id; });
            if (squadron == source.squadrons.end()) shares.emplace(id, PopulationShare{unit->owner, population_share(population, 1)});
            else for (const auto craft : squadron->members)
                shares.emplace(craft, PopulationShare{unit->owner, population_share(population, static_cast<std::uint32_t>(squadron->members.size()))});
        }
        if (source.campaign) for (const auto& upgrade : source.campaign->upgrades) {
            auto account = std::find_if(ledgers.begin(), ledgers.end(), [&](const auto& row) { return row.player == upgrade.owner; });
            if (next_id == invalid_entity_id || next_id == std::numeric_limits<EntityId>::max()) {
                initialization_error = detail::diagnostic(diagnostic_codes::resource_limit, "campaign upgrade allocator exhausted");
                break;
            }
            account->completed.push_back(CompletedBuild{upgrade.type, upgrade.holder, next_id++});
            ++account->lifetime[upgrade.type];
        }
        live.reserve(source.units.size());
        for (const auto& unit : source.units) {
            if (const auto* profile = combat.find(unit.type_id); profile && profile->planetary_weapon)
                special_weapons.emplace(unit.entity_id, SpecialWeaponState{});
            // TSW-02: a super weapon object needs the battle's TSW setup (targets, conflict gate); without it the
            // behaviour stays inert, as in any battle that never carried the data.
            if (const auto* profile = combat.find(unit.type_id); profile && profile->tactical_super_weapon && source.tsw)
                tsw_states.emplace(unit.entity_id, TswState{});
            live.push_back(new_unit(unit, 0));
            live.back().garrison_unit = unit.garrison_unit; // WU-37 (#9433): initial escort object
            live.back().state.garrison_unit = false;
            auto slots = radar_slots(unit.type_id);
            if (!slots.empty()) { record_radar_applied(named_ability_locks, unit.owner, unit.type_id); radar_roster.emplace(unit.entity_id, std::move(slots)); }
            if (const auto* health = durability.find(unit.type_id))
                if (const auto* handlers = abilities.find(unit.type_id))
                    for (const auto& point : health->hardpoints)
                        if (!point.special_ability_name.empty())
                            static_cast<void>(set_named_ability_lock(named_ability_locks, unit.owner,
                                *handlers, point.special_ability_name, false));
        }
        // WST-41: the story's locks win over what the objects themselves unlock at the start, and units of the type that
        // arrive later read them too. Known and open: a later arrival with a hardpoint that names the same ability unlocks
        // it again and so overwrites a story REMOVE. A type or name no profile has is ignored.
        if (source.campaign)
            for (const auto& lock : source.campaign->ability_locks)
                if (const auto* handlers = abilities.find(lock.type))
                    static_cast<void>(set_named_ability_lock(named_ability_locks, lock.player, *handlers, lock.ability, lock.locked));
        if (source.campaign) { // WST-42/43: what the campaign's story left switched
            story_world.retreat_blocked = source.campaign->retreat_blocked;
            story_world.reinforcement_blocked = source.campaign->reinforcement_blocked;
            story_world.fog_off = source.campaign->fog_off;
        }
        auto radar = publish_named_abilities(live, named_ability_locks, radar_roster, InlineExecutor{});
        if (!radar) initialization_error = radar.error();
        else snapshot_players = std::move(radar).value();
        rebuild(live, false);
        // Partial-table sessions retain setup bindings; only bound hangars can consume them.
        const bool creation_tables = !motion.squadrons.spawners.empty();
        for (const auto& binding : source.free_garrisons) {
            for (const auto type : binding.templates) {
                if (creation_tables && motion.squadrons.find_squadron(type) == nullptr && motion.find(type) == nullptr
                    && durability.find(type) == nullptr) {
                    initialization_error = detail::diagnostic(diagnostic_codes::invalid_setup,
                        "free garrison template has no bound creation profile");
                }
            }
            free_garrisons.push_back({binding, binding.registered, std::nullopt, {}});
        }
        bind_squadrons(live);
        // FS-51/52, #6523: setup already supplies attached rosters. Apply member
        // defaults first, then the container request; pre-attachment creation is
        // unobservable in this representation and remains a separate seam.
        if (std::any_of(live.begin(), live.end(), [&](const LiveUnit& unit) {
                const auto* profile = abilities.find(unit.state.type_id);
                return profile && (!profile->default_member_abilities.empty()
                    || std::any_of(profile->abilities.begin(), profile->abilities.end(), [](const auto& ability) {
                        return ability.active_by_default && ability.kind == AbilityKind::replenish_wingmen;
                    }));
            })) {
            UnitStage staged(std::move(live));
            detail::MapStage<CraftState> staged_crafts(crafts);
            detail::MapStage<SquadronState> staged_minds(minds);
            auto staged_groups = squadrons.copy();
            std::vector<EntityId> born_spawners;
            std::vector<PlayerCommand> pad_requests;
            std::vector<BattleEconomyCue> cues;
            EconomyStage stage{ledgers, arrivals, shares, staged_crafts, staged_minds, staged_groups,
                born_spawners, earners, next_id, pads, construction, pad_requests, pad_stage, construction_stage, cues};
            std::vector<EntityId> created;
            created.reserve(source.units.size());
            for (const auto& unit : source.units) created.push_back(unit.entity_id);
            if (const auto applied = request_creation_defaults(created, staged, stage, 0); !applied)
                initialization_error = applied.error();
            staged_crafts.commit();
            staged_minds.commit();
            squadrons = std::move(staged_groups);
            live = staged.release();
            rebuild(live, false);
        }
        if (source.campaign && !source.campaign->upgrades.empty() && !bonus_categories.empty()) {
            std::map<EntityId, TypeId> containers;
            for (const auto& u : source.campaign->upgrades) {
                const auto holder = std::find_if(live.begin(), live.end(), [&](const auto& row) { return row.state.entity_id == u.holder; });
                containers.emplace(u.holder, holder->state.type_id);
            }
            auto profiles = build_bonus_profiles(ledgers, containers, InlineExecutor{});
            if (!profiles) initialization_error = profiles.error();
            else {
                for (auto& unit : live) {
                    const auto applied = apply_bonuses(unit, bonuses_for(unit));
                    if (!applied) { initialization_error = applied.error(); break; }
                }
                committed_bonus_profiles = bonus_profiles;
                rebuild(live, false);
            }
        }
        if (source.domain != BattleDomain::land && !economy.command_bonuses.empty()) {
            auto ledger = update_command_ledger(live, 0, InlineExecutor{});
            if (!ledger) initialization_error = ledger.error();
            else {
                const auto applied = apply_command_bonuses(live, ledger.value(), ledgers, 0, InlineExecutor{});
                if (!applied) initialization_error = applied.error();
                else command_ledger = std::move(ledger).value();
            }
            rebuild(live, false);
        }
        // validate_setup and validate_sensors have already proved that the sensor field
        // builds and that every rotation converts.
        if (fog_rules) {
            core::load_profile::Scope fog_scope(core::load_profile::Phase::fog);
            // Tick zero marks every revealer's circle; there is no service before the first
            // step. The inline executor runs the same partitions a step does.
            const auto field = SensorField::build(source.players, source.units, sensors, {}, command_ledger.reveal_multipliers,
                squadrons).value();
            fog.emplace(*fog_rules, source.players);
            fog->set_switched_off(story_world.fog_off); // WST-42
            // Land's expanded units and commanders will seed their own first circles.
            if (source.domain != BattleDomain::land || !tracks_player_reveal())
                static_cast<void>(fog->advance(0, false, revealers(field, source.units), InlineExecutor{}));
            if (tracks_player_reveal()) last_fog_multipliers=fog_multipliers(command_ledger);
        }
        // OA-03: after the tick-zero fog, so each arriving object has marked its circle where it will stand.
        if (source.opening_arrival && !initialization_error) {
            if (const auto started = start_opening_arrival(live); !started) initialization_error = started.error();
            else rebuild(live, false);
        }
        publish_staged(live, {}, {});
    }

bool TacticalSession::Impl::opening_arrival_member(const EntityId id) const {
        if (!setup.opening_arrival) return false;
        const auto& listed = setup.opening_arrival->units;
        if (std::binary_search(listed.begin(), listed.end(), id)) return true;
        return std::any_of(setup.squadrons.begin(), setup.squadrons.end(), [&](const Squadron& squadron) {
            return std::binary_search(listed.begin(), listed.end(), squadron.container)
                && std::find(squadron.members.begin(), squadron.members.end(), id) != squadron.members.end();
        });
    }

bool TacticalSession::Impl::arrivals_held() const noexcept {
        return setup.story && setup.opening_arrival && setup.opening_arrival->held && !story_world.opening_released;
    }

core::Result<void> TacticalSession::Impl::start_opening_arrival(std::vector<LiveUnit>& live) {
        using Void = core::Result<void>;
        const auto unit_at = [&live](const EntityId id) -> LiveUnit* {
            const auto found = std::lower_bound(live.begin(), live.end(), id,
                [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
            return found != live.end() && found->state.entity_id == id ? &*found : nullptr;
        };
        const auto& listed = setup.opening_arrival->units;
        // OA-04: how far ahead along its lane each listed object (a squadron by its container) ends, from a common point.
        std::vector<math::Fixed> ahead;
        ahead.reserve(listed.size());
        const auto origin = unit_at(listed.front())->state.position; // validate_setup proved every listed unit
        for (const auto id : listed) {
            const auto& unit = *unit_at(id);
            const auto direction = facing_direction(unit.state.rotation);
            if (!direction) return Void::failure(direction.error());
            const auto dx = math::subtract(unit.state.position.x, origin.x);
            const auto dy = math::subtract(unit.state.position.y, origin.y);
            if (!dx || !dy) return Void::failure(dx ? dy.error() : dx.error());
            const auto x = math::multiply(dx.value(), direction.value().x);
            const auto y = math::multiply(dy.value(), direction.value().y);
            if (!x || !y) return Void::failure(x ? y.error() : x.error());
            const auto sum = math::add(x.value(), y.value());
            if (!sum) return Void::failure(sum.error());
            ahead.push_back(sum.value());
        }
        const auto [rear, front] = std::minmax_element(ahead.begin(), ahead.end());
        const std::int64_t base = rear->raw();
        const std::int64_t span = front->raw() - base;
        for (std::size_t index = 0; index < listed.size(); ++index) {
            const auto id = listed[index];
            // OA-04: h = trunc(4 f) x 5 + r, clamped to 24; f = 0.5 for a formation no deeper than one unit.
            const std::int64_t quarter = span > math::Fixed::scale ? (4 * (ahead[index].raw() - base)) / span : 2;
            CombatRandom random(setup.seed, 0, id, opening_arrival_slot);
            const auto head_start = std::min<std::uint32_t>(static_cast<std::uint32_t>(quarter) * 5U + random.uniform(1, 4), 24U);
            // Our frame counts one behind the original's counter until the first step; a held arrival waits at the counter.
            const auto frame = setup.story && setup.opening_arrival->held ? head_start : head_start - 1U;
            std::vector<EntityId> parts{id};
            for (const auto& squadron : squadrons) {
                if (squadron.container != id) continue;
                for (const auto member : squadron.members) if (member != id) parts.push_back(member);
            }
            for (const auto part : parts) {
                auto* unit = unit_at(part);
                if (unit == nullptr) continue;
                const auto direction = facing_direction(unit->state.rotation);
                if (!direction) return Void::failure(direction.error());
                ArrivalState arrival{frame, unit->state.position, direction.value()};
                arrival.opening = true;
                const auto start = arrival_position(arrival);
                if (!start) return Void::failure(start.error());
                unit->state.position = start.value();
                arrivals.emplace(part, arrival);
            }
        }
        return Void::success();
    }

void TacticalSession::Impl::add_starbase(const UnitState& unit) {
        if (victory.condition == VictoryCondition::none
            || !std::binary_search(victory.starbase_types.begin(), victory.starbase_types.end(), unit.type_id)
            || (setup.domain != BattleDomain::land
                && !std::binary_search(victory.contenders.begin(), victory.contenders.end(), unit.owner))) {
            return;
        }
        const StarbaseEntry entry{unit.entity_id, unit.owner};
        starbases.insert(std::upper_bound(starbases.begin(), starbases.end(), entry,
                             [](const StarbaseEntry& left, const StarbaseEntry& right) { return left.unit < right.unit; }),
            entry);
    }

std::optional<DurabilityState> TacticalSession::Impl::entering_durability(
    const DurabilityProfile* profile, const EntityId unit, const std::uint64_t frame) const {
        if (profile == nullptr) return std::nullopt;
        auto state = full_durability(*profile);
        if (durability.damage) {
            const auto& rules = *durability.damage;
            CombatRandom shield(setup.seed, frame, unit, shield_phase_slot);
            state.next_shield_frame = frame + shield.uniform(0, rules.shield_recharge_frames - 1U);
            if (has_energy_pool(*profile, rules)) {
                CombatRandom energy(setup.seed, frame, unit, energy_phase_slot);
                state.next_energy_frame = frame + energy.uniform(0, rules.energy_recharge_frames - 1U);
            }
        }
        return state;
    }

LiveUnit TacticalSession::Impl::new_unit(const UnitState& unit, const std::uint64_t frame) const {
        const auto* profile = base_profile(unit.owner, unit.type_id);
        const auto* fighting = combat.find(unit.type_id);
        auto live = LiveUnit{unit, entering_durability(profile, unit.entity_id, frame),
            motion.find(unit.type_id) != nullptr ? std::optional(MotionState{}) : std::nullopt, math::Fixed{},
            math::Fixed{},
            fighting != nullptr && !fighting->planetary_weapon ? std::optional(initial_combat(*fighting, setup.seed, frame, unit.entity_id))
                                : std::nullopt,
            std::nullopt, entering_abilities(unit.type_id, unit.owner)};
        if (live.abilities) {
            const auto& ability_profile = *abilities.find(unit.type_id);
            // FS-51/FD-81: ordinary default requests occur before creation returns.
            // Team dispatch after attachment is handled at the team creation seam (FS-52).
            if (!ability_profile.dispatch_defaults_to_members) {
                for (std::size_t i = 0; i < ability_profile.abilities.size(); ++i) {
                    const auto& ability = ability_profile.abilities[i];
                    // WSD-13: a default-on SELF_DESTRUCT counts down from creation (a mod's death leftovers).
                    if (!ability.active_by_default
                        || (ability.kind != AbilityKind::interdict && ability.kind != AbilityKind::self_destruct)) continue;
                    const auto switched = activate_ability(ability, live.abilities->slots[i], ability_gate(live, frame), frame);
                    if (switched.changed && ability.kind == AbilityKind::interdict) {
                        // A newborn has no move to halt: clearing the order is the same stop that the team path
                        // below reaches through plan_order (FS-51/52).
                        live.state.order = {};
                        live.motion = live.motion ? std::optional(MotionState{}) : std::nullopt;
                        live.speed = {};
                    }
                }
            }
            const auto& handlers = ability_profile.special;
            for (std::size_t i = 0; i < handlers.size(); ++i) {
                if (handlers[i].kind != SpecialAbilityKind::force_healing) continue;
                // WSH-06: immediate first eligible poll with a keyed 0..1-frame creation phase.
                CombatRandom random(setup.seed, frame, unit.entity_id, healing_initial_poll_slot);
                live.abilities->special.slots[i].next_service_frame = frame + random.uniform(0, 1);
            }
        }
        return live;
    }

const DurabilityProfile* TacticalSession::Impl::health_profile(const LiveUnit& unit) const noexcept {
        return unit.upgraded_durability ? &*unit.upgraded_durability : base_profile(unit.state.owner, unit.state.type_id);
    }

core::Result<void> TacticalSession::Impl::bind_profiles(const DifficultyScale& scale) {
    auto at = std::lower_bound(owner_profiles.begin(), owner_profiles.end(), scale.player,
        [](const OwnerProfiles& row, PlayerId id) { return row.owner < id; });
    if (at != owner_profiles.end() && at->owner == scale.player) at = owner_profiles.erase(at);
    if (scale.health == StoryDifficulty::one && scale.shield == StoryDifficulty::one) return core::Result<void>::success();
    OwnerProfiles scaled{scale.player, {}};
    scaled.profiles.reserve(durability.profiles.size());
    for (const auto& profile : durability.profiles) {
        auto changed = scale_profile(profile, scale);
        if (!changed) return core::Result<void>::failure(changed.error());
        scaled.profiles.push_back(std::move(changed).value());
    }
    owner_profiles.insert(at, std::move(scaled));
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::Impl::switch_difficulty(const ScriptStoryPayload& command, UnitStage* staged) {
    const auto player = command.player;
    const auto& d = command.difficulty;
    // The entry tables describe the initial controller. Thereafter the log supplies the AI flag,
    // including for an AI whose factors are all unity and therefore have no durability row.
    const auto prior = active_switches.find(player);
    const bool was_ai = prior != active_switches.end() ? prior->second.flag
        : durability.difficulty_of(player) || std::any_of(economy.players.begin(), economy.players.end(),
            [player](const auto& account) { return account.player == player && account.ai; });
    active_switches.insert_or_assign(player, command);
    for (auto& account : economy.players) if (account.player == player) {
        account.ai = command.flag;
        account.credit_multiplier = d.credits;
        account.ai_build_time_multiplier = d.build_time;
    }
    auto& scales = durability.difficulty;
    auto at = std::lower_bound(scales.begin(), scales.end(), player,
        [](const DifficultyScale& row, PlayerId id) { return row.player < id; });
    const DifficultyScale neutral{player}, next{player, d.hull, d.shields, d.damage};
    const bool present = at != scales.end() && at->player == player;
    const auto previous = present ? *at : neutral;
    if (present) at = scales.erase(at);
    if (next != neutral) scales.insert(at, next);
    const bool maxima_changed = previous.health != next.health || previous.shield != next.shield;
    if (!maxima_changed && (!was_ai || (next.health == StoryDifficulty::one && next.shield == StoryDifficulty::one)))
        return core::Result<void>::success();

    // A restore already has the changed hit points. Only a live switch changes them.
    std::vector<std::pair<LiveUnit*, DurabilityProfile>> affected;
    if (staged) for (auto [id, unit] : *staged) {
        if (unit.state.owner != player || !unit.durability) continue;
        if (const auto* old = health_profile(unit)) affected.emplace_back(&unit, *old);
    }
    if (maxima_changed) {
        if (auto bound = bind_profiles(next); !bound) return bound;
    }
    for (const auto& [unit, old] : affected)
        if (auto applied = apply_bonuses(*unit, unit->upgrade_bonuses, BonusAdjustment::ownership, &old, was_ai ? &next : nullptr); !applied)
            return applied;
    return core::Result<void>::success();
}

const DurabilityProfile* TacticalSession::Impl::base_profile(const PlayerId owner, const TypeId type) const noexcept {
        if (!owner_profiles.empty()) {
            const auto scaled = std::lower_bound(owner_profiles.begin(), owner_profiles.end(), owner,
                [](const OwnerProfiles& entry, const PlayerId id) { return entry.owner < id; });
            if (scaled != owner_profiles.end() && scaled->owner == owner) {
                const auto at = std::lower_bound(durability.profiles.begin(), durability.profiles.end(), type,
                    [](const DurabilityProfile& profile, const TypeId id) { return profile.type_id < id; });
                if (at == durability.profiles.end() || at->type_id != type) return nullptr;
                return &scaled->profiles[static_cast<std::size_t>(at - durability.profiles.begin())];
            }
        }
        return durability.find(type);
    }

core::Result<math::Fixed> TacticalSession::Impl::caused_damage(const math::Fixed mode, const PlayerId owner) const {
        const auto* scale = durability.difficulty.empty() ? nullptr : durability.difficulty_of(owner);
        if (scale == nullptr || scale->damage.raw() == math::Fixed::scale) return core::Result<math::Fixed>::success(mode);
        return math::multiply(mode, scale->damage);
    }

TacticalSession::TacticalSession(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
TacticalSession::TacticalSession(TacticalSession&&) noexcept = default;
TacticalSession& TacticalSession::operator=(TacticalSession&&) noexcept = default;
TacticalSession::~TacticalSession() = default;

core::Result<TacticalSession> TacticalSession::create(const TacticalSetup& setup,
    const std::span<const SensorProfile> sensors, const DurabilityTable& durability, const MotionTable& motion,
    const std::optional<FogRules>& fog, const CombatTable& combat, const VictoryRules& victory,
    const AbilityTable& abilities, const EconomyRules& economy, const MapBox& map_box, core::LoadNoteBuffer* load_notes) {
    auto valid = validate_setup(setup);
    if (valid && setup.domain == BattleDomain::land) {
        return core::Result<TacticalSession>::failure(detail::diagnostic(
            diagnostic_codes::land_provider_unavailable, "land tactical provider unavailable: terrain field required (L1)"));
    }
    if (valid && (setup.campaign.has_value() != economy.campaign
        || (setup.campaign && !campaign_accounts_match(setup.campaign->players, economy))))
        valid = core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "campaign setup and economy binding differ"));
    if (valid) {
        valid = validate_sensors(sensors);
    }
    if (!valid) return core::Result<TacticalSession>::failure(valid.error());
    core::LoadNoteBuffer local_notes;
    auto owned_durability = prepare_durability(durability, load_notes ? *load_notes : local_notes);
    if (!owned_durability) return core::Result<TacticalSession>::failure(owned_durability.error());
    // Preserve the profile-empty binding gate: footprint-only tables did not have a refusal here.
    auto owned_motion = motion.profiles.empty()
        ? core::Result<MotionTable>::success(motion)
        : prepare_motion(motion, load_notes ? *load_notes : local_notes);
    if (!owned_motion) return core::Result<TacticalSession>::failure(owned_motion.error());
    // SMS-02: a squadron's paced lane reads the multiplier, so a profile-empty table is checked for it too.
    if (motion.profiles.empty()) {
        valid = validate_speed_multiplier(motion.rules.speed_multiplier);
        if (valid) valid = validate_squadron_table(motion.squadrons);
    }
    if (valid && fog) {
        valid = validate_fog_rules(*fog);
    }
    if (valid) {
        valid = validate_combat(combat);
    }
    if (valid) {
        valid = validate_victory(victory, setup.players);
    }
    if (valid) {
        valid = validate_abilities(abilities);
    }
    if (!valid) {
        return core::Result<TacticalSession>::failure(valid.error());
    }
    auto owned_economy = prepare_economy(economy, setup.players, load_notes ? *load_notes : local_notes);
    if (!owned_economy) return core::Result<TacticalSession>::failure(owned_economy.error());
    auto impl = std::make_unique<Impl>(setup, sensors, owned_durability.value(), owned_motion.value(), fog, combat, victory,
        abilities, owned_economy.value(), map_box);
    if (impl->initialization_error) return core::Result<TacticalSession>::failure(*impl->initialization_error);
    return core::Result<TacticalSession>::success(TacticalSession(std::move(impl)));
}

core::Result<TacticalSession> TacticalSession::from_replay(const TacticalReplay& replay,
    const std::span<const SensorProfile> sensors, const DurabilityTable& durability, const MotionTable& motion,
    const std::optional<FogRules>& fog, const CombatTable& combat, const VictoryRules& victory,
    const AbilityTable& abilities, const EconomyRules& economy, const MapBox& map_box, core::LoadNoteBuffer* load_notes) {
    auto valid = validate_replay(replay);
    if (valid && replay.setup.domain == BattleDomain::land) {
        return core::Result<TacticalSession>::failure(detail::diagnostic(
            diagnostic_codes::land_provider_unavailable, "land tactical provider unavailable: terrain field required (L1)"));
    }
    if (valid && (replay.setup.campaign.has_value() != economy.campaign
        || (replay.setup.campaign && !campaign_accounts_match(replay.setup.campaign->players, economy))))
        valid = core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "campaign replay and economy binding differ"));
    if (valid && replay.setup.match_policy.value_or(SkirmishMatchPolicy{}) != economy.match_policy) {
        return core::Result<TacticalSession>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "replay match policy does not match the bound skirmish economy policy"));
    }
    if (valid) {
        valid = validate_sensors(sensors);
    }
    if (!valid) return core::Result<TacticalSession>::failure(valid.error());
    core::LoadNoteBuffer local_notes;
    auto owned_durability = prepare_durability(durability, load_notes ? *load_notes : local_notes);
    if (!owned_durability) return core::Result<TacticalSession>::failure(owned_durability.error());
    // Preserve the profile-empty binding gate: footprint-only tables did not have a refusal here.
    auto owned_motion = motion.profiles.empty()
        ? core::Result<MotionTable>::success(motion)
        : prepare_motion(motion, load_notes ? *load_notes : local_notes);
    if (!owned_motion) return core::Result<TacticalSession>::failure(owned_motion.error());
    // SMS-02: a squadron's paced lane reads the multiplier, so a profile-empty table is checked for it too.
    if (motion.profiles.empty()) {
        valid = validate_speed_multiplier(motion.rules.speed_multiplier);
        if (valid) valid = validate_squadron_table(motion.squadrons);
    }
    if (valid && fog) {
        valid = validate_fog_rules(*fog);
    }
    if (valid) {
        valid = validate_combat(combat);
    }
    if (valid) {
        valid = validate_victory(victory, replay.setup.players);
    }
    if (valid) {
        valid = validate_abilities(abilities);
    }
    if (!valid) {
        return core::Result<TacticalSession>::failure(valid.error());
    }
    auto owned_economy = prepare_economy(economy, replay.setup.players, load_notes ? *load_notes : local_notes);
    if (!owned_economy) return core::Result<TacticalSession>::failure(owned_economy.error());
    auto session = TacticalSession(
        std::make_unique<Impl>(replay.setup, sensors, owned_durability.value(), owned_motion.value(), fog, combat, victory, abilities,
            owned_economy.value(), map_box));
    if (session.impl_->initialization_error) return core::Result<TacticalSession>::failure(*session.impl_->initialization_error);
    for (const auto& command : replay.commands) {
        const auto submitted = session.submit(command);
        if (!submitted) {
            return core::Result<TacticalSession>::failure(submitted.error());
        }
    }
    for (const auto& key : replay.paused_frame) session.mark_paused_frame(key);
    session.impl_->bind_parking(replay.parking_transition);
    session.impl_->turn_transition = replay.turn_transition;
    session.impl_->searched_ticks = replay.searched_ticks;
    for (const auto& record : replay.object_turns) {
        if (const auto submitted = session.submit_object_turn(record); !submitted)
            return core::Result<TacticalSession>::failure(submitted.error());
    }
    return core::Result<TacticalSession>::success(std::move(session));
}

core::Result<TacticalSession> TacticalSession::create(const TacticalSetup& setup, const TacticalContent& content, core::LoadNoteBuffer* load_notes) {
    if (setup.domain != content.domain) {
        return core::Result<TacticalSession>::failure(detail::diagnostic(
            diagnostic_codes::invalid_setup, "tactical setup and content battle domains differ"));
    }
    auto resolved = setup;
    if (auto valid = validate_setup(resolved); !valid) return core::Result<TacticalSession>::failure(valid.error());
    if (setup.domain == BattleDomain::land) {
        if (!content.land_terrain) return core::Result<TacticalSession>::failure(detail::diagnostic(
            diagnostic_codes::land_provider_unavailable, "land tactical provider unavailable: terrain field required (L1)"));
        if (setup.campaign || !setup.squadrons.empty())
            return core::Result<TacticalSession>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "land movement host does not support campaign or space squadrons"));
        core::LoadNoteBuffer local_notes;
        auto owned_durability = prepare_durability(content.durability, load_notes ? *load_notes : local_notes);
        if (!owned_durability) return core::Result<TacticalSession>::failure(owned_durability.error());
        if (auto valid = validate_combat(content.combat); !valid)
            return core::Result<TacticalSession>::failure(valid.error());
        if (auto valid = validate_victory(content.victory, resolved.players); !valid)
            return core::Result<TacticalSession>::failure(valid.error());
        // WLAB-01 (#3238): the land ability rows reach the session; an empty table keeps every land unit ability-free.
        if (auto valid = validate_abilities(content.abilities); !valid)
            return core::Result<TacticalSession>::failure(valid.error());
        // LC-54..57: the land session runs the shared economy and pad services on the authored land profiles. A content
        // without rows (no players) keeps the previous inert economy.
        auto owned_economy = prepare_economy(content.economy, resolved.players, load_notes ? *load_notes : local_notes);
        if (!owned_economy) return core::Result<TacticalSession>::failure(owned_economy.error());
        // LC-85/86: the land sensor rows and fog grid; a content without them keeps the unfogged land session.
        if (auto valid = validate_sensors(content.sensors); !valid) return core::Result<TacticalSession>::failure(valid.error());
        if (content.fog) if (auto valid = validate_fog_rules(*content.fog); !valid)
            return core::Result<TacticalSession>::failure(valid.error());
        // Land owns locomotion; the same authored combat and durability rows bind its members.
        auto impl = std::make_unique<Impl>(resolved, content.sensors, owned_durability.value(), MotionTable{},
            content.fog, content.combat, content.victory, content.abilities, owned_economy.value(), content.map_box, &content.land);
        if (impl->initialization_error) return core::Result<TacticalSession>::failure(*impl->initialization_error);
        if (auto initialized = impl->initialize_land(content); !initialized)
            return core::Result<TacticalSession>::failure(initialized.error());
        for (const auto& [parent, child] : content.land.initial_pad_children) {
            const auto pad = impl->pads.find(parent);
            const auto parent_unit = std::find_if(resolved.units.begin(), resolved.units.end(),
                [&](const auto& unit) { return unit.entity_id == parent; });
            const auto child_unit = std::find_if(resolved.units.begin(), resolved.units.end(),
                [&](const auto& unit) { return unit.entity_id == child; });
            if (pad == impl->pads.end() || parent_unit == resolved.units.end() || child_unit == resolved.units.end()
                || parent == child || parent_unit->owner != child_unit->owner || pad->second.constructed != 0)
                return core::Result<TacticalSession>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                    "invalid initial land pad child"));
            pad->second.constructed = child;
        }
        // Initial children decide which pads are occupied before the first order can place a formation.
        if (!session_detail::land_refresh_pads(*impl->land, impl->pads, {}))
            return core::Result<TacticalSession>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
                "land pad body is outside the supported range"));
        return core::Result<TacticalSession>::success(TacticalSession(std::move(impl)));
    }
    if (content.retreat) resolve_cinematic_seats(resolved, content.economy.players);
    auto result = create(resolved, content.sensors, content.durability, content.motion, content.fog, content.combat,
        content.victory, content.abilities, content.economy, content.map_box, load_notes);
    if (result && content.retreat) {
        auto configured = result.value().configure_retreat(*content.retreat);
        if (!configured) return core::Result<TacticalSession>::failure(configured.error());
    }
    return result;
}

core::Result<TacticalSession> TacticalSession::from_replay(const TacticalReplay& replay,
    const TacticalContent& content, core::LoadNoteBuffer* load_notes) {
    if (replay.setup.domain == BattleDomain::land) {
        if (auto valid = validate_replay(replay); !valid) return core::Result<TacticalSession>::failure(valid.error());
        // validate_replay checks the record internally. Direct playback must also match the mounted adapter.
        if ((content.land_content_identity || replay.setup.match_identity)
            && content.land_content_identity != replay.setup.content_identity)
            return core::Result<TacticalSession>::failure(detail::diagnostic(
                sim::match_identity_mismatch_code,
                "This land battle recording cannot be played because the current land battle data differs from the recorded data. "
                "(land-content)"));
    }
    auto result = create(replay.setup, content, load_notes);
    if (!result) return result;
    for (const auto& command : replay.commands)
        if (auto submitted = result.value().submit(command); !submitted) return core::Result<TacticalSession>::failure(submitted.error());
    for (const auto& key : replay.paused_frame) result.value().mark_paused_frame(key);
    result.value().impl_->bind_parking(replay.parking_transition);
    result.value().impl_->turn_transition = replay.turn_transition;
    result.value().impl_->searched_ticks = replay.searched_ticks;
    for (const auto& record : replay.object_turns) {
        if (record.tick >= replay.final_tick_count) {
            return core::Result<TacticalSession>::failure(detail::diagnostic(diagnostic_codes::malformed,
                "object-turn record tick is not less than final tick count"));
        }
        if (auto submitted = result.value().submit_object_turn(record); !submitted) return core::Result<TacticalSession>::failure(submitted.error());
    }
    return result;
}



core::Result<EntityId> TacticalSession::stage_spawn(const UnitState& unit) {
    if (impl_->land) return core::Result<EntityId>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
        "land creation is bound by the setup company expansion"));
    if (impl_->object_turn_running) {
        return core::Result<EntityId>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "stage_spawn during an object-turn provider call"));
    }
    if (!impl_->setup.controllers && (unit.control != UnitControl::none || unit.controller_seat.value != 0))
        return core::Result<EntityId>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "staged controller metadata requires the battle controller policy"));
    if (!impl_->teams.contains(unit.owner)) {
        return core::Result<EntityId>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "staged unit owner " + std::to_string(unit.owner) + " is not a declared player"));
    }
    if (impl_->next_id == invalid_entity_id) {
        return core::Result<EntityId>::failure(detail::diagnostic(diagnostic_codes::resource_limit,
            "stable ID space exhausted"));
    }
    const auto transform = math::to_matrix(unit.rotation, unit.position);
    if (!transform) {
        return core::Result<EntityId>::failure(transform.error());
    }
    auto state = unit;
    state.entity_id = impl_->next_id;
    state.order = Order{};
    if (auto assigned = impl_->attribute_output(state, unit.controller_seat, state.entity_id); !assigned)
        return core::Result<EntityId>::failure(assigned.error());
    auto live = impl_->sorted_live();
    live.push_back(impl_->new_unit(state, impl_->completed_tick));
    auto next_after_creation = state.entity_id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : state.entity_id + 1;
    const auto* defaults = impl_->abilities.find(state.type_id);
    if (defaults && std::any_of(defaults->abilities.begin(), defaults->abilities.end(), [](const auto& ability) {
            return ability.kind == AbilityKind::replenish_wingmen && ability.active_by_default;
        })) {
        UnitStage staged(std::move(live));
        auto accounts = impl_->ledgers;
        auto arrivals = impl_->arrivals;
        auto shares = impl_->shares;
        auto flights = impl_->crafts;
        auto orders = impl_->minds;
        detail::MapStage<CraftState> staged_flights(flights);
        detail::MapStage<SquadronState> staged_orders(orders);
        auto groups = impl_->squadrons.copy();
        auto earners = impl_->earners;
        auto pads = impl_->pads;
        auto construction = impl_->construction;
        ObjectStage<PadState> pad_stage;
        ObjectStage<ConstructionState> construction_stage;
        std::vector<EntityId> born_spawners;
        std::vector<PlayerCommand> pad_requests;
        std::vector<BattleEconomyCue> cues;
        Impl::EconomyStage stage{accounts, arrivals, shares, staged_flights, staged_orders, groups,
            born_spawners, earners, next_after_creation, pads, construction, pad_requests, pad_stage, construction_stage, cues};
        const std::array<EntityId, 1> created{state.entity_id};
        const auto applied = impl_->request_creation_defaults(created, staged, stage, impl_->completed_tick);
        if (!applied) return core::Result<EntityId>::failure(applied.error());
        staged_flights.commit(); staged_orders.commit();
        impl_->ledgers = std::move(accounts); impl_->arrivals = std::move(arrivals); impl_->shares = std::move(shares);
        impl_->crafts = std::move(flights); impl_->minds = std::move(orders); impl_->squadrons = std::move(groups);
        impl_->earners = std::move(earners);
        live = staged.release();
    }
    auto locks = impl_->named_ability_locks;
    if (const auto* health = impl_->durability.find(state.type_id))
        if (const auto* handlers = impl_->abilities.find(state.type_id))
            for (const auto& point : health->hardpoints)
                if (!point.special_ability_name.empty())
                    static_cast<void>(set_named_ability_lock(locks, state.owner, *handlers, point.special_ability_name, false));
    std::optional<Impl::CommandLedger> command_ledger;
    if (!impl_->economy.command_bonuses.empty()) {
        auto changed = impl_->update_command_ledger(live, state.entity_id, InlineExecutor{}, nullptr, {}, &locks);
        if (!changed) return core::Result<EntityId>::failure(changed.error());
        command_ledger.emplace(std::move(changed).value());
        const auto applied = impl_->apply_command_bonuses(live, *command_ledger, impl_->ledgers, 0, InlineExecutor{});
        if (!applied) return core::Result<EntityId>::failure(applied.error());
    }
    if (!impl_->economy.upgrades.empty() && !command_ledger) {
        const auto holder = std::find_if(live.begin(), live.end(), [&](const auto& row) { return row.state.entity_id == state.entity_id; });
        const auto applied = impl_->apply_bonuses(*holder, impl_->bonuses_for(*holder, true));
        if (!applied) return core::Result<EntityId>::failure(applied.error());
    }
    auto roster = impl_->radar_roster;
    auto slots = impl_->radar_slots(state.type_id);
    if (!slots.empty()) roster.emplace(state.entity_id, std::move(slots));
    if (roster != impl_->radar_roster || locks != impl_->named_ability_locks) {
        auto radar = impl_->publish_named_abilities(live, locks, roster, InlineExecutor{});
        if (!radar) return core::Result<EntityId>::failure(radar.error());
        impl_->snapshot_players = std::move(radar).value();
    }
    impl_->named_ability_locks = std::move(locks);
    impl_->rebuild(live, false);
    if (command_ledger) { impl_->command_ledger = std::move(*command_ledger); impl_->fog_modifiers_dirty=impl_->tracks_player_reveal(); }
    if (impl_->motion.squadrons.find_spawner(state.type_id, state.owner) != nullptr) {
        impl_->spawners.emplace(state.entity_id,
            initial_spawner(impl_->setup.seed, impl_->completed_tick + 1, state.entity_id));
    }
    impl_->add_starbase(state);
    if (impl_->economy.earner_stream(state.type_id) != nullptr) impl_->earners.emplace_back(state.entity_id, state.owner);
    if (impl_->economy.pads.point(state.type_id) != nullptr) {
        impl_->pads.emplace(state.entity_id, PadState{state.owner});
        impl_->pad_stage.initialized = false;
    }
    impl_->next_id = next_after_creation;
    const auto& published = *impl_->current_snapshot;
    impl_->publish_staged(live, {published.events().begin(), published.events().end()},
        {published.combat_events().begin(), published.combat_events().end()});
    return core::Result<EntityId>::success(state.entity_id);
}

core::Result<void> TacticalSession::stage_remove(const EntityId unit) {
    if (impl_->land) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
        "land movement host does not support external destruction"));
    if (impl_->object_turn_running) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "stage_remove during an object-turn provider call"));
    }
    auto live = impl_->sorted_live();
    const auto found = std::find_if(
        live.begin(), live.end(), [&](const LiveUnit& entry) { return entry.state.entity_id == unit; });
    if (found == live.end()) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
            "staged removal of unit " + std::to_string(unit) + ", which is not live"));
    }
    for (const auto& squadron : impl_->squadrons) {
        if (squadron.container == unit
            || std::find(squadron.members.begin(), squadron.members.end(), unit) != squadron.members.end()) {
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                "staged removal of unit " + std::to_string(unit) + ", which belongs to a squadron"));
        }
    }
    live.erase(found);
    auto ledgers = impl_->ledgers;
    const bool sources_changed = impl_->prune_upgrade_holders(ledgers, live);
    std::optional<Impl::CommandLedger> command_ledger;
    if (!impl_->economy.command_bonuses.empty()) {
        auto changed = impl_->update_command_ledger(live, impl_->next_id, InlineExecutor{}, &ledgers, {},
            &impl_->named_ability_locks);
        if (!changed) return core::Result<void>::failure(changed.error());
        command_ledger.emplace(std::move(changed).value());
        const auto applied = impl_->apply_command_bonuses(live, *command_ledger, ledgers, 0, InlineExecutor{});
        if (!applied) return applied;
    }
    if (sources_changed && !impl_->bonus_categories.empty()) {
        std::map<EntityId, TypeId> containers;
        for (const auto& account : ledgers) for (const auto& held : account.completed) {
            const auto station = std::lower_bound(live.begin(), live.end(), held.station,
                [](const LiveUnit& entry, const EntityId id) { return entry.state.entity_id < id; });
            if (station != live.end() && station->state.entity_id == held.station) containers.emplace(held.station, station->state.type_id);
        }
        const auto profiles = impl_->build_bonus_profiles(ledgers, containers, InlineExecutor{});
        if (!profiles) return profiles;
        // Staging is outside the tick: publish the reconciled profiles and unit maxima atomically.
        std::vector<CombatBonuses> categories(impl_->bonus_categories.size());
        for (auto& entry : live) {
            if (command_ledger) break;
            const auto retained = impl_->profile_bonuses({entry.state.owner, entry.state.type_id}, ledgers, containers, categories, true, true);
            const auto removed = impl_->apply_bonuses(entry, retained, Impl::BonusAdjustment::loss);
            if (!removed) return removed;
            const auto applied = impl_->apply_bonuses(entry, impl_->bonuses_for(entry), Impl::BonusAdjustment::gain);
            if (!applied) return applied;
        }
    }
    auto roster = impl_->radar_roster;
    if (roster.erase(unit) != 0) {
        auto radar = impl_->publish_named_abilities(live, impl_->named_ability_locks, roster, InlineExecutor{});
        if (!radar) return core::Result<void>::failure(radar.error());
        impl_->snapshot_players = std::move(radar).value();
    }
    impl_->rebuild(live, false);
    impl_->ledgers = std::move(ledgers);
    if (command_ledger) { impl_->command_ledger = std::move(*command_ledger); impl_->fog_modifiers_dirty=impl_->tracks_player_reveal(); }
    if (sources_changed && !impl_->bonus_categories.empty()) impl_->committed_bonus_profiles.swap(impl_->bonus_profiles);
    impl_->spawners.erase(unit);
    impl_->pads.erase(unit);
    impl_->construction.erase(unit);
    impl_->pad_stage.initialized = false;
    impl_->construction_stage.initialized = false;
    for (auto& [id, state] : impl_->pads) {
        static_cast<void>(id);
        if (state.under_construction == unit) state.under_construction = invalid_entity_id;
        if (state.constructed == unit) state.constructed = invalid_entity_id;
    }
    // A staged removal is the recorder's deletion, not a destruction: it decides nothing (VT-12).
    std::erase_if(impl_->starbases, [&](const StarbaseEntry& entry) { return entry.unit == unit; });
    const auto& published = *impl_->current_snapshot;
    impl_->publish_staged(live, {published.events().begin(), published.events().end()},
        {published.combat_events().begin(), published.combat_events().end()});
    return core::Result<void>::success();
}



} // namespace eawr::sim::tactical
