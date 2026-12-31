#include "eawr/core/load_profile.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/tactical/combat_modifiers.hpp"

#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/math/trig.hpp"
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

std::optional<math::Vec3> reinforcement_search_candidate(const math::Vec3& requested,
    const std::uint32_t attempt, const math::Fixed yaw,
    const std::optional<std::array<math::Fixed, 4>>& bounds) {
    math::Vec3 point = requested;
    if (attempt != 0) {
        // SAE-10: positive 36-degree steps from the reverse arrival facing, +500 per ring.
        const auto ring = static_cast<std::int64_t>(1 + (attempt - 1) / 10);
        const auto angle = math::add(yaw, math::Fixed::from_integer(180 + 36 * ((attempt - 1) % 10)).value());
        if (!angle) return std::nullopt;
        const auto direction = planar_direction(angle.value());
        if (!direction) return std::nullopt;
        const auto radius = math::Fixed::from_integer(500 * ring);
        if (!radius) return std::nullopt;
        const auto dx = math::multiply(radius.value(), direction.value().x);
        const auto dy = math::multiply(radius.value(), direction.value().y);
        if (!dx || !dy) return std::nullopt;
        const auto x = math::add(requested.x, dx.value());
        const auto y = math::add(requested.y, dy.value());
        if (!x || !y) return std::nullopt;
        point.x = x.value(); point.y = y.value();
    }
    if (bounds) {
        point.x = std::clamp(point.x, (*bounds)[0], (*bounds)[2]);
        point.y = std::clamp(point.y, (*bounds)[1], (*bounds)[3]);
    }
    return point;
}

std::size_t TacticalSession::Impl::ownership_slot(const PlayerId player, const TypeId type) const {
        const OwnershipKey key{player, type};
        const auto found = std::lower_bound(ownership_keys.begin(), ownership_keys.end(), key);
        return found != ownership_keys.end() && *found == key ? static_cast<std::size_t>(found - ownership_keys.begin()) : ownership_keys.size();
    }

void TacticalSession::Impl::adjust_owned(const UnitState& unit, const bool added) {
        const auto slot = ownership_slot(unit.owner, purchase_identity(unit));
        if (slot == ownership_keys.size()) return;
        if (added) ++ownership_counts[slot];
        else if (ownership_counts[slot] != 0) --ownership_counts[slot];
    }

core::Result<void> TacticalSession::Impl::count_owned(const std::vector<LiveUnit>& units, const PartitionExecutor& executor) {
        // Workers resolve each unit's key slot into its own scratch entry; the totals are one ordered
        // O(units) pass, not a tick_partition_count x keys counter table that is filled and reduced.
        ownership_slots.resize(units.size());
        const auto counted = executor.execute_phase("production-counts", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, units.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& state = units[index].state;
                ownership_slots[index] = static_cast<std::uint32_t>(ownership_slot(state.owner, purchase_identity(state)));
            }
        });
        if (!counted) return counted;
        std::fill(ownership_counts.begin(), ownership_counts.end(), 0);
        for (const auto slot : ownership_slots) {
            if (slot != ownership_keys.size()) ++ownership_counts[slot];
        }
        return core::Result<void>::success();
    }

bool TacticalSession::ownership_census_matches_recount_for_testing(const PartitionExecutor& executor) {
    const auto live = impl_->sorted_live();
    std::vector<std::uint64_t> expected(impl_->ownership_keys.size());
    for (const auto& unit : live) {
        const auto key = std::make_pair(unit.state.owner, purchase_identity(unit.state));
        const auto found = std::find(impl_->ownership_keys.begin(), impl_->ownership_keys.end(), key);
        if (found != impl_->ownership_keys.end()) ++expected[static_cast<std::size_t>(found - impl_->ownership_keys.begin())];
    }
    const auto saved = impl_->ownership_counts;
    const bool counted = static_cast<bool>(impl_->count_owned(live, executor));
    const bool match = counted && impl_->ownership_counts == expected && impl_->committed_ownership_counts == expected;
    impl_->ownership_counts = saved;
    return match;
}

CombatBonuses TacticalSession::Impl::bonuses_for(const LiveUnit& unit, const bool committed) const {
        const auto slot = ownership_slot(unit.state.owner, unit.state.type_id);
        return slot != ownership_keys.size() ? (committed ? committed_bonus_profiles[slot] : bonus_profiles[slot]) : CombatBonuses{};
    }

CombatBonuses TacticalSession::Impl::profile_bonuses(const OwnershipKey key, const std::vector<PlayerEconomy>& accounts,
    const std::map<EntityId, TypeId>& containers, const std::span<CombatBonuses> categories, const bool total,
    const bool retained_only) const {
        std::fill(categories.begin(), categories.end(), CombatBonuses{});
        for (const auto& account : accounts) {
            if (!allied(account.player, key.first)) continue;
            for (const auto& held : account.completed) {
                const auto container = containers.find(held.station);
                if (held.script_identity == 0 && (container == containers.end() || container->second == key.second)) continue;
                if (retained_only) {
                    const auto previous = std::find_if(ledgers.begin(), ledgers.end(),
                        [&](const auto& old) { return old.player == account.player; });
                    if (previous == ledgers.end()) continue;
                    const auto old = std::find_if(previous->completed.begin(), previous->completed.end(), [&](const CompletedBuild& before) {
                        return before.object == held.object && before.type == held.type;
                    });
                    if (old == previous->completed.end()) continue;
                    const auto host = handles.find(old->station);
                    if (old->script_identity == 0 && (host == handles.end() || registry.get<Identity>(host->second).type_id == key.second)) continue;
                }
                const auto* upgrade = economy.upgrade(held.type);
                if (upgrade == nullptr) continue;
                for (const auto& bonus : upgrade->bonuses) {
                    if (!std::binary_search(bonus.applicable.begin(), bonus.applicable.end(), key.second)) continue;
                    auto& largest = categories[static_cast<std::size_t>(std::lower_bound(bonus_categories.begin(), bonus_categories.end(),
                        bonus.stacking_category) - bonus_categories.begin())];
                    // WPR-51/WHE-55: retain negative-only categories; zero is absent.
                    accumulate_combat_bonus(largest, bonus.percentages);
                }
            }
        }
        if (!total) return {};
        return sum_combat_bonus_categories(categories);
    }

core::Result<void> TacticalSession::Impl::build_bonus_profiles(const std::vector<PlayerEconomy>& accounts,
    const std::map<EntityId, TypeId>& containers, const PartitionExecutor& executor) {
        return executor.execute_phase("upgrade-profiles", tick_partition_count, [&](const std::size_t partition) {
            const auto range = partition_range(partition, ownership_keys.size());
            const auto categories = std::span(bonus_parts).subspan(partition * bonus_categories.size(), bonus_categories.size());
            for (auto slot = range.begin; slot < range.end; ++slot) {
                bonus_profiles[slot] = profile_bonuses(ownership_keys[slot], accounts, containers, categories);
            }
        });
    }

bool TacticalSession::Impl::modifier_enabled(const CommandBonusProfile& profile, const PlayerId owner,
    const NamedAbilityLocks& locks, const std::vector<PlayerEconomy>& accounts) const {
    // WRB-13: a held upgrade's enable is taken as the later write, so it also wins over a lock.
    return profile.ability_name.empty()
        || named_ability_enabled(locks, owner, profile.type, profile.ability_name, profile.initially_enabled)
        || upgrade_enables(accounts, owner, profile.type, profile.ability_name);
}

core::Result<TacticalSession::Impl::CommandLedger> TacticalSession::Impl::update_command_ledger(
    const std::vector<LiveUnit>& live, const EntityId first_new, const PartitionExecutor& executor,
    const std::vector<PlayerEconomy>* staged_accounts, const std::span<const EntityId> returning,
    const NamedAbilityLocks* staged_locks) const {
    using Result = core::Result<CommandLedger>;
    using math::Fixed;
    CommandLedger result;
    const auto& current_accounts = staged_accounts ? *staged_accounts : ledgers;
    const auto& current_locks = staged_locks ? *staged_locks : named_ability_locks;
    const auto find = [&](const EntityId id) -> const LiveUnit* {
        const auto found = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& unit, const EntityId value) { return unit.state.entity_id < value; });
        return found != live.end() && found->state.entity_id == id ? &*found : nullptr;
    };
    const auto contained_type = [](auto&& self, const std::vector<CarriedObject>& objects, const EntityId id) -> TypeId {
        for (const auto& object : objects) {
            if (object.entity_id == id) return object.type_id;
            if (const auto type = self(self, object.members, id); type != 0) return type;
        }
        return 0;
    };
    std::array<std::vector<CommandSource>, tick_partition_count> retained;
    const auto retired = executor.execute_phase("command-source-retire-events", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, command_ledger.sources.size());
        for (auto index = range.begin; index < range.end; ++index) {
            const auto& source = command_ledger.sources[index];
            const auto& profile = economy.command_bonuses[source.profile];
            const auto* host = find(source.host);
            const auto type = host == nullptr ? TypeId{} : source.id == source.host ? host->state.type_id
                : contained_type(contained_type, host->state.contained, source.id);
            if (host == nullptr) continue;
            if (type == profile.type && (!profile.battlefield || std::binary_search(profile.enabled_players.begin(), profile.enabled_players.end(), host->state.owner)))
                retained[partition].push_back(source);
        }
    });
    if (!retired) return Result::failure(retired.error());
    for (auto& part : retained) result.sources.insert(result.sources.end(),
        std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
    const auto first = static_cast<std::size_t>(std::lower_bound(live.begin(), live.end(), first_new,
        [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; }) - live.begin());
    // A land garrison exit restores an old identity below the allocation cursor.
    const auto scan_begin = returning.empty() ? first : std::size_t{0};
    const auto newly_present = [&](std::size_t index) {
        const auto id = live[index].state.entity_id;
        return index >= first || (std::binary_search(returning.begin(), returning.end(), id) && !handles.contains(id));
    };
    std::array<std::vector<CommandSource>, tick_partition_count> born;
    const auto registered = executor.execute_phase("command-source-events", tick_partition_count, [&](const std::size_t partition) {
        const auto add = [&](const EntityId id, const EntityId host, const TypeId type) {
            const auto begin = std::lower_bound(economy.command_bonuses.begin(), economy.command_bonuses.end(), type,
                [](const CommandBonusProfile& profile, const TypeId value) { return profile.type < value; });
            for (auto it = begin; it != economy.command_bonuses.end() && it->type == type; ++it)
                if (!it->battlefield || std::binary_search(it->enabled_players.begin(), it->enabled_players.end(), find(host)->state.owner)) born[partition].push_back({id, host, static_cast<std::size_t>(it - economy.command_bonuses.begin()), {}});
        };
        const auto riders = [&](auto&& self, const std::vector<CarriedObject>& objects, const EntityId host) -> void {
            for (const auto& object : objects) {
                add(object.entity_id, host, object.type_id);
                self(self, object.members, host);
            }
        };
        const auto range = partition_range(partition, live.size() - scan_begin);
        for (auto offset = range.begin; offset < range.end; ++offset) {
            const auto index = scan_begin + offset;
            if (!newly_present(index)) continue;
            const auto& unit = live[index];
            add(unit.state.entity_id, unit.state.entity_id, unit.state.type_id);
            riders(riders, unit.state.contained, unit.state.entity_id);
        }
    });
    if (!registered) return Result::failure(registered.error());
    const auto existing = result.sources.size();
    for (auto& part : born) result.sources.insert(result.sources.end(),
        std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
    // GC player effects share the existing partitioned notification phase.
    // Source, profile, player, category, then the defence, reveal, stealth-duration and capture-time deltas and the
    // special-weapon flag: the total order starts with the source, so ties below are partition independent.
    using PlayerContribution = std::tuple<EntityId, std::size_t, PlayerId, std::uint32_t, Fixed, Fixed, Fixed, Fixed, bool>;
    std::array<std::vector<PlayerContribution>, tick_partition_count> player_parts;
    const auto notified = executor.execute_phase("command-recipient-events", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, result.sources.size());
        for (auto index = range.begin; index < range.end; ++index) {
            auto& source = result.sources[index];
            const auto* host = find(source.host);
            const auto& profile = economy.command_bonuses[source.profile];
            if (profile.battlefield) {
                source.targets.clear();
                // WBR-04/05: a source that is switched off, or reversed, stays registered and adds nothing.
                if (profile.reverse || !modifier_enabled(profile, host->state.owner, current_locks, current_accounts)) continue;
                for (const auto& player : setup.players) {
                    if (profile.all_allies ? !allied(host->state.owner, player.player_id) : host->state.owner != player.player_id) continue;
                    player_parts[partition].emplace_back(source.id, source.profile, player.player_id,
                        profile.bonus.stacking_category, profile.bonus.percentages[4], profile.reveal_delta,
                        profile.stealth_delta, profile.capture_delta, profile.special_weapons);
                }
                continue; // player ledger: no recipient type, distance or visibility discovery
            }
            std::erase_if(source.targets, [&](const EntityId target) { return find(target) == nullptr; });
            // WHE-53/54: existing applications survive an owner change; qualify only notifications.
            const auto begin = index < existing ? scan_begin : std::size_t{0};
            for (auto target_index = begin; target_index < live.size(); ++target_index) {
                if (index < existing && !newly_present(target_index)) continue;
                const auto& target = live[target_index];
                if (!target.durability || (source.id == target.state.entity_id && !profile.apply_to_self)
                    || !std::binary_search(profile.bonus.applicable.begin(), profile.bonus.applicable.end(), target.state.type_id)) continue;
                const auto player = std::find_if(setup.players.begin(), setup.players.end(),
                    [&](const Player& value) { return value.player_id == target.state.owner; });
                if (profile.specific_faction != 0 ? player == setup.players.end() || player->faction_id != profile.specific_faction
                    : !allied(host->state.owner, target.state.owner)) continue;
                source.targets.push_back(target.state.entity_id);
            }
            std::sort(source.targets.begin(), source.targets.end());
            source.targets.erase(std::unique(source.targets.begin(), source.targets.end()), source.targets.end());
        }
    });
    if (!notified) return Result::failure(notified.error());
    std::sort(result.sources.begin(), result.sources.end(), [](const auto& left, const auto& right) {
        return std::pair{left.id, left.profile} < std::pair{right.id, right.profile};
    });
    if (setup.campaign) result.sources.erase(std::unique(result.sources.begin(), result.sources.end(), [](const auto& a, const auto& b) {
        return a.id == b.id && a.profile == b.profile;
    }), result.sources.end());
    // WBR-04/05: a reversed ability leaves its entries when it ends (its source is gone or it is switched off) and takes them
    // back when it runs again. The committed sources, locks and upgrades give the state before, so evaluating one change twice
    // is harmless.
    if (!staged_locks) result.lasting = command_ledger.lasting; // construction and restore: nothing ends
    else if (keeps_lasting_modifiers()) {
        std::map<std::pair<EntityId, std::size_t>, PlayerId> lasting;
        for (const auto& row : command_ledger.lasting) lasting.emplace(std::pair{row.source, row.profile}, row.owner);
        for (const auto& before : command_ledger.sources) {
            const auto& profile = economy.command_bonuses[before.profile];
            const auto committed = handles.find(before.host);
            if (!profile.battlefield || !profile.reverse || committed == handles.end()) continue;
            const auto owner = live_at(before.host, committed->second).state.owner;
            const bool ran = modifier_enabled(profile, owner, named_ability_locks, ledgers);
            const auto after = std::find_if(result.sources.begin(), result.sources.end(),
                [&](const auto& source) { return source.id == before.id && source.profile == before.profile; });
            const bool runs = after != result.sources.end()
                && modifier_enabled(profile, find(after->host)->state.owner, current_locks, current_accounts);
            if (ran && !runs) lasting.insert_or_assign(std::pair{before.id, before.profile}, owner);
            else if (!ran && runs) lasting.erase(std::pair{before.id, before.profile});
        }
        for (const auto& [key, owner] : lasting) result.lasting.push_back({key.first, key.second, owner});
    }
    // Ordered sparse commit: no target discovery or per-entity work in this reduction.
    for (std::size_t index = 0; index < result.sources.size(); ++index)
        for (const auto target : result.sources[index].targets) result.recipients[target].push_back(index);
    // Ordered sparse reduction of staged source/player entries, never a live-unit pass.
    std::vector<PlayerContribution> contributions;
    // LC-52 / WBR-02..05: merge held entries before the signed category maximum.
    // Restore uses committed accounts. A transfer changes the holder, not the buyer.
    // WBR-01, WST-03: in space a held reveal upgrade serves its buyer while the object exists (WBR-05).
    if (!setup.campaign) {
        const bool ground = setup.domain == BattleDomain::land;
        for (const auto& account : current_accounts) for (const auto& held : account.completed) {
            if (held.script_identity) continue;
            const auto* row = ground ? economy.capture_upgrade(held.type) : economy.reveal_upgrade(held.type);
            if (!row) continue;
            const auto* holder = find(held.station);
            if (!holder || (ground && ((holder->durability && holder->durability->hull.raw() <= 0)
                || !allied(account.player, holder->state.owner)))) continue;
            const auto index = static_cast<std::size_t>(row - economy.command_bonuses.data());
            for (const auto& player : setup.players) {
                if (row->all_allies ? !allied(account.player, player.player_id) : account.player != player.player_id) continue;
                contributions.emplace_back(held.object, index, player.player_id, row->bonus.stacking_category,
                    Fixed{}, row->reveal_delta, Fixed{}, row->capture_delta, false);
            }
        }
    }
    for (const auto& row : result.lasting) {
        const auto& profile = economy.command_bonuses[row.profile];
        for (const auto& player : setup.players) {
            if (profile.all_allies ? !allied(row.owner, player.player_id) : row.owner != player.player_id) continue;
            contributions.emplace_back(row.source, row.profile, player.player_id, profile.bonus.stacking_category,
                profile.bonus.percentages[4], profile.reveal_delta, profile.stealth_delta, profile.capture_delta,
                profile.special_weapons);
        }
    }
    for (auto& part : player_parts) contributions.insert(contributions.end(),
        std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
    // WBR-01: the total order starts with the source ID, so an equal-magnitude tie below is won by the lowest
    // source ID whatever partition produced each entry.
    std::sort(contributions.begin(), contributions.end());
    contributions.erase(std::unique(contributions.begin(), contributions.end()), contributions.end());
    // Defence, reveal, stealth duration and capture time, per player and stacking category.
    std::map<std::pair<PlayerId, std::uint32_t>, std::array<std::optional<Fixed>, 4>> reduced;
    std::set<PlayerId> special_players;
    for (const auto& [actor, profile, player, category, defence, reveal, stealth, capture, special] : contributions) {
        (void)actor; (void)profile;
        if (special) special_players.insert(player);
        auto& values = reduced[{player, category}]; const std::array incoming{defence, reveal, stealth, capture};
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (incoming[i] == Fixed{}) continue;
            if (!values[i]) values[i] = incoming[i];
            // WGT-50 / WBR-01: defence keeps the signed maximum; player reveal
            // keeps the greatest magnitude. Strict comparison retains stable source
            // order for ties; zero is an ordinary category and categories add.
            // WBR-02: stealth duration and capture time keep the signed maximum of their category.
            else if (i != 1) values[i] = std::max(*values[i], incoming[i]);
            else {
                const auto magnitude = [](Fixed value) {
                    const auto raw = static_cast<std::uint64_t>(value.raw());
                    return value < Fixed{} ? std::uint64_t{0} - raw : raw;
                };
                if (magnitude(incoming[i]) > magnitude(*values[i])) values[i] = incoming[i];
            }
        }
    }
    // WBR-02: the ledgers' common floor: a summed delta never goes below -0.99.
    const auto delta_floor = player_modifier_floor;
    std::map<PlayerId, Fixed> capture_sums;
    for (const auto& [key, values] : reduced) {
        if (values[0]) result.battlefield_defence[key.first].emplace_back(key.second, *values[0]);
        if (values[2]) result.stealth_categories[key.first].emplace_back(key.second, *values[2]);
        if (values[3]) {
            auto sum = math::add(capture_sums[key.first], *values[3]); if (!sum) return Result::failure(sum.error());
            capture_sums[key.first] = sum.value();
        }
        if (values[1]) {
            auto at = std::lower_bound(result.reveal_multipliers.begin(), result.reveal_multipliers.end(), key.first,
                [](const auto& value, PlayerId player) { return value.first < player; });
            if (at == result.reveal_multipliers.end() || at->first != key.first)
                at = result.reveal_multipliers.insert(at, {key.first, Fixed::from_raw(Fixed::scale)});
            auto sum = math::add(at->second, *values[1]); if (!sum) return Result::failure(sum.error());
            at->second = sum.value();
        }
    }
    // The reveal multiplier is one plus the summed deltas, floored like every other float ledger.
    for (auto& row : result.reveal_multipliers)
        row.second = std::max(row.second, Fixed::from_raw(Fixed::scale + delta_floor.raw()));
    for (const auto& [player, sum] : capture_sums) result.capture_adjustments.emplace_back(player, std::max(sum, delta_floor));
    result.special_weapon_players.assign(special_players.begin(), special_players.end());
    if (!result.reveal_multipliers.empty()) if (auto valid=validate_sensors(sensors,result.reveal_multipliers); !valid) return Result::failure(valid.error());
    return Result::success(std::move(result));
}

CombatBonuses TacticalSession::Impl::command_bonuses_for(const LiveUnit& unit, const CommandLedger& ledger,
    const std::vector<PlayerEconomy>& accounts, const std::map<EntityId, TypeId>& containers,
    const std::span<CombatBonuses> categories, const UnitStage* effect_world, const bool targeted_effects,
    const std::optional<PlayerId> owner, const bool retained_only) const {
    static_cast<void>(profile_bonuses({owner.value_or(unit.state.owner), unit.state.type_id}, accounts, containers, categories, false, retained_only));
    // WHE-55: zero is no contribution; a negative category starts at its first actual value.
    const auto found = ledger.recipients.find(unit.state.entity_id);
    if (found != ledger.recipients.end()) for (const auto source : found->second) {
        if (retained_only) {
            const auto before = command_ledger.recipients.find(unit.state.entity_id);
            if (before == command_ledger.recipients.end()) continue;
            const auto& wanted = ledger.sources[source];
            if (std::none_of(before->second.begin(), before->second.end(), [&](const std::size_t old) {
                const auto& value = command_ledger.sources[old];
                return value.id == wanted.id && value.profile == wanted.profile;
            })) continue;
        }
        const auto& bonus = economy.command_bonuses[ledger.sources[source].profile].bonus;
        const auto category = static_cast<std::size_t>(std::lower_bound(bonus_categories.begin(), bonus_categories.end(),
            bonus.stacking_category) - bonus_categories.begin());
        auto contribution = bonus.percentages;
        if (!unit.durability || !health_profile(unit)->powered) contribution[2] = {};
        if (!unit.durability || health_profile(unit)->max_shields.raw() == 0) contribution[3] = {};
        accumulate_combat_bonus(categories[category], contribution);
    }
    const auto battlefield = ledger.battlefield_defence.find(owner.value_or(unit.state.owner));
    if (battlefield != ledger.battlefield_defence.end()) for (const auto& [category_id, value] : battlefield->second) {
        const auto category = static_cast<std::size_t>(std::lower_bound(bonus_categories.begin(), bonus_categories.end(), category_id) - bonus_categories.begin());
        CombatBonuses contribution{}; contribution[4] = value;
        accumulate_combat_bonus(categories[category], contribution);
    }
    if (unit.abilities) {
        const auto* nested = beam_profile(unit, AbilityKind::leech_shields);
        const auto* profile = abilities.find(unit.state.type_id);
        const auto slot = profile ? ability_slot(*profile, AbilityKind::leech_shields) : std::nullopt;
        if (nested && slot && unit.abilities->slots[*slot].active) {
            const auto category = std::lower_bound(bonus_categories.begin(), bonus_categories.end(), 0U);
            if (category != bonus_categories.end() && *category == 0) {
                CombatBonuses contribution{};
                contribution[1] = nested->leech_damage_bonus; // WLS-02, WHE-55: category 0 adds to damage.
                accumulate_combat_bonus(categories[static_cast<std::size_t>(category - bonus_categories.begin())], contribution);
            }
        }
    }
    if (targeted_effects) static_cast<void>(accumulate_concentrate_bonus(unit.state.entity_id, categories, effect_world));
    return sum_combat_bonus_categories(categories);
}

core::Result<void> TacticalSession::Impl::apply_command_bonuses(std::vector<LiveUnit>& live, const CommandLedger& ledger,
    const std::vector<PlayerEconomy>& accounts, const EntityId first, const PartitionExecutor& executor) const {
    std::map<EntityId, TypeId> containers;
    for (const auto& account : accounts) for (const auto& held : account.completed) {
        const auto found = std::lower_bound(live.begin(), live.end(), held.station,
            [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; });
        if (found != live.end() && found->state.entity_id == held.station) containers.emplace(held.station, found->state.type_id);
    }
    std::vector<CombatBonuses> scratch(tick_partition_count * bonus_categories.size());
    std::array<std::optional<core::Diagnostic>, tick_partition_count> errors{};
    const auto begin = static_cast<std::size_t>(std::lower_bound(live.begin(), live.end(), first,
        [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; }) - live.begin());
    const auto applied = executor.execute_phase("command-bonuses", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, live.size() - begin);
        const auto categories = std::span(scratch).subspan(partition * bonus_categories.size(), bonus_categories.size());
        for (auto offset = range.begin; offset < range.end; ++offset) {
            auto& unit = live[begin + offset];
            // WHE-18/19/55: remove lost sources first (clamp only), then apply gained sources'
            // signed maximum delta. A single gain flag would heal removed negative sources.
            const auto retained = handles.contains(unit.state.entity_id)
                ? command_bonuses_for(unit, ledger, accounts, containers, categories, nullptr, true, std::nullopt, true)
                : CombatBonuses{};
            const auto removed = apply_bonuses(unit, retained, BonusAdjustment::loss);
            if (!removed) { errors[partition] = removed.error(); break; }
            const auto changed = apply_bonuses(unit, command_bonuses_for(unit, ledger, accounts, containers, categories), BonusAdjustment::gain);
            if (!changed) { errors[partition] = changed.error(); break; }
        }
    });
    if (!applied) return applied;
    for (const auto& error : errors) if (error) return core::Result<void>::failure(*error);
    return core::Result<void>::success();
}

void TacticalSession::Impl::lose_tech(PlayerEconomy& account, const CompletedBuild& held) const {
    if (setup.campaign) return; // WPR-87: only a standalone battle lowers tech
    const auto* upgrade = economy.upgrade(held.type);
    if (upgrade != nullptr && upgrade->loss_lowers_tech && account.tech_level > 0) --account.tech_level;
}

bool TacticalSession::Impl::prune_upgrade_holders(std::vector<PlayerEconomy>& accounts,
    const std::vector<LiveUnit>& live) const {
        bool changed = false;
        for (auto& account : accounts) {
            std::erase_if(account.completed, [&](CompletedBuild& held) {
                if (held.script_identity != 0) return false; // SSU-03: no station owns a direct-created object.
                const auto current = std::lower_bound(live.begin(), live.end(), held.station,
                    [](const LiveUnit& unit, const EntityId id) { return unit.state.entity_id < id; });
                const bool standalone_land = !setup.campaign && setup.domain == BattleDomain::land;
                // U-R4-06: provisionally treat a holder becoming hostile like a lost holder.
                const bool standing = current != live.end() && current->state.entity_id == held.station;
                if (standing && (!standalone_land || allied(account.player, current->state.owner))) return false;
                // LR4-24 / WPR-57: only a completed object may move. Search on holder loss, using the research
                // owner's faction: the allied players in setup order, then each one's units in entity order.
                if (standalone_land) {
                    const auto* owner = player_of(account.player);
                    if (owner != nullptr) for (const auto& player : setup.players) for (const auto& candidate : live) {
                        if (candidate.state.owner != player.player_id || candidate.state.entity_id == held.station
                            || !allied(account.player, candidate.state.owner)
                            || !economy.player(candidate.state.owner) || economy.pads.child(candidate.state.type_id)) continue;
                        const auto* pad = economy.pads.point(candidate.state.type_id);
                        if (pad && pad->build_pad) continue;
                        const auto* menu = economy.menu(candidate.state.type_id, owner->faction_id);
                        const auto* option = menu && menu->station_producer ? menu->find(held.type) : nullptr;
                        if (!option || option->kind != BuildKind::upgrade) continue;
                        if (economy.capture_upgrade(held.type) && (!option->available || !pad || !pad->captures)) continue;
                        const auto* profile = economy.upgrade(held.type);
                        if (profile && !profile->ability_enables.empty() && !option->available) continue;
                        held.station = candidate.state.entity_id;
                        changed = true;
                        return false;
                    }
                    // WPR-87: only a destroyed card costs tech. A holder that changed hands is not known to destroy its cards.
                    if (!standing) lose_tech(account, held);
                    changed = true;
                    return true;
                }
                if (setup.campaign) {
                    const auto owner = std::find_if(setup.players.begin(), setup.players.end(), [&](const auto& p) { return p.player_id == account.player; });
                    if (owner != setup.players.end()) for (const auto& player : setup.players) {
                        if (!std::binary_search(economy.campaign_playable_factions.begin(), economy.campaign_playable_factions.end(), player.faction_id)
                            || !allied(player.player_id, account.player)) continue;
                        for (const auto& unit : live) {
                            if (unit.state.owner != player.player_id || unit.state.entity_id == held.station) continue;
                            const auto* menu = economy.menu(unit.state.type_id, owner->faction_id);
                            if (menu && std::any_of(menu->options.begin(), menu->options.end(), [&](const auto& option) { return option.type == held.type; })) {
                                held.station = unit.state.entity_id; changed = true; return false;
                            }
                        }
                    }
                    changed = true; return true; // WGT-51: no holder removes campaign persistence.
                }
                const auto* upgrade = economy.upgrade(held.type);
                // U-BP-6: mine-host loss does not establish deletion of a modifier object.
                if (upgrade != nullptr && !upgrade->income_modifiers.empty()) return false;
                // WPR-57: the skirmish search, over the allied holders' lists for the upgrade owner's faction. Several stations
                // per side come from custom maps. The players go in setup order, and each one's units in entity order. Losing a
                // pending level-up with its station is a project choice.
                const auto* owner = upgrade != nullptr && upgrade->level_up ? nullptr : player_of(account.player);
                if (owner != nullptr) for (const auto& player : setup.players) for (const auto& candidate : live) {
                    if (candidate.state.owner != player.player_id || candidate.state.entity_id == held.station
                        || !allied(account.player, candidate.state.owner)
                        || economy.player(candidate.state.owner) == nullptr // WPR-57: allied playable players only
                        || (candidate.durability && candidate.durability->hull.raw() <= 0)) continue;
                    const auto* menu = economy.menu(candidate.state.type_id, owner->faction_id);
                    const auto* option = menu != nullptr ? menu->find(held.type) : nullptr;
                    if (option == nullptr || option->kind != BuildKind::upgrade) continue;
                    held.station = candidate.state.entity_id;
                    changed = true;
                    return false;
                }
                lose_tech(account, held);
                changed = true;
                return true;
            });
        }
        return changed;
    }

SeatId TacticalSession::Impl::output_controller(const PlayerId owner, const SeatId preferred,
    const std::uint64_t ordinal) const {
    if (!setup.controllers) return {};
    const auto& policy = *setup.controllers;
    const auto faction = std::find_if(policy.factions.begin(), policy.factions.end(),
        [&](const auto& row) { return row.player == owner; });
    if (faction == policy.factions.end()) return {};
    const auto kind = faction->mode == FactionController::humans ? SeatKind::human : SeatKind::ai;
    const auto eligible = [&](const auto& row) { return row.player == owner && row.active && row.kind == kind; };
    const auto count = std::count_if(policy.seats.begin(), policy.seats.end(), eligible);
    if (count == 0 && faction->mode == FactionController::passive) {
        for (const auto& row : policy.seats) if (row.player == owner && row.seat == preferred) return preferred;
        for (const auto& row : policy.seats) if (row.player == owner) return row.seat;
    }
    if (count == 0) return {};
    for (const auto& row : policy.seats)
        if (eligible(row) && row.seat == preferred) return preferred;
    auto choice = ordinal % static_cast<std::uint64_t>(count);
    for (const auto& row : policy.seats) if (eligible(row)) {
        if (choice == 0) return row.seat;
        --choice;
    }
    return {};
}

bool TacticalSession::Impl::shared_controller_type(const TypeId type) const {
    if (land && land->seller(type)) return false;
    const auto* profile = combat.find(type);
    const auto* footprint = motion.footprint(type);
    const bool mobile = motion.find(type) || (footprint && footprint->locomotor)
        || motion.squadrons.find_squadron(type) || motion.squadrons.find_craft(type);
    // A ship may carry the build-pad behaviour (a mod's flagship): it stays its commander's unless it is a capture point.
    const auto* pad = economy.pads.point(type);
    return (profile && (profile->star_base || profile->planetary_weapon))
        || (pad != nullptr && (pad->captures || !mobile))
        || std::any_of(economy.pads.construction.begin(), economy.pads.construction.end(),
            [&](const auto& row) { return row.type == type || row.constructed == type; })
        || (!mobile && std::any_of(economy.menus.begin(), economy.menus.end(),
            [&](const auto& menu) { return menu.station == type; }))
        || (footprint && footprint->layer == SpaceLayer::static_object && !footprint->locomotor);
}

core::Result<void> TacticalSession::Impl::attribute_output(UnitState& unit, const SeatId preferred,
    const std::uint64_t ordinal) const {
    if (!setup.controllers) return core::Result<void>::success();
    unit.controller_seat = {};
    unit.control = UnitControl::none;
    if (unit.barrage_source != invalid_entity_id) return core::Result<void>::success();
    if (std::none_of(setup.controllers->factions.begin(), setup.controllers->factions.end(),
            [&](const auto& row) { return row.player == unit.owner; })) return core::Result<void>::success();
    if (shared_controller_type(unit.type_id)) {
        unit.control = UnitControl::shared_structure;
        return core::Result<void>::success();
    }
    unit.controller_seat = output_controller(unit.owner, preferred, ordinal);
    if (unit.controller_seat.value == 0) return core::Result<void>::failure(
        detail::diagnostic(diagnostic_codes::invalid_command, "battle output has no eligible controller"));
    unit.control = UnitControl::mobile;
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::Impl::transfer_owner(LiveUnit& unit, const PlayerId owner,
    const CombatBonuses& bonuses, const EntityId controller_root) const {
    // WTA-46: a unit moving between players whose difficulty scales its health or shield differently
    // keeps its hull and shield percentages against the new owner's maxima (WNO-42).
    std::optional<DurabilityProfile> before;
    if (!owner_profiles.empty() && unit.durability && unit.state.owner != owner
        && base_profile(unit.state.owner, unit.state.type_id) != base_profile(owner, unit.state.type_id))
        if (const auto* current = health_profile(unit)) before = *current;
    UnitState controller{unit.state.entity_id, unit.state.type_id, owner};
    controller.barrage_source = unit.state.barrage_source;
    controller.control = unit.state.control;
    controller.controller_seat = unit.state.controller_seat;
    if (unit.state.owner != owner) {
        if (auto assigned = attribute_output(controller, {}, controller_root != invalid_entity_id
                ? controller_root : unit.state.entity_id); !assigned) return assigned;
    }
    return session_detail::transfer_owner(unit, owner, [&](LiveUnit& changed) {
        changed.state.control = controller.control;
        changed.state.controller_seat = controller.controller_seat;
        if (setup.controllers && changed.abilities && changed.abilities->pending_buzz_position)
            changed.abilities->pending_buzz_controller = output_controller(owner, controller.controller_seat,
                controller_root != invalid_entity_id ? controller_root : unit.state.entity_id);
        return apply_bonuses(changed, bonuses, BonusAdjustment::ownership, before ? &*before : nullptr);
    });
}

core::Result<void> TacticalSession::Impl::apply_bonuses(LiveUnit& unit, const CombatBonuses& bonuses,
    const BonusAdjustment adjustment, const DurabilityProfile* const previous, const DifficultyScale* replacement) const {
        using Void = core::Result<void>;
        if (unit.upgrade_bonuses == bonuses && previous == nullptr) return Void::success();
        const auto* base = base_profile(unit.state.owner, unit.state.type_id);
        if (base != nullptr && unit.durability) {
            auto changed = *base;
            const auto old = previous != nullptr ? *previous : *health_profile(unit);
            const auto raise = [&](const math::Fixed initial, const std::size_t stat) {
                return math::multiply(initial, math::Fixed::from_raw(math::Fixed::scale + bonuses[stat].raw()));
            };
            // Raised health saturates at max_raised_health_raw, so a hull and a shield still add up in int64.
            const auto raise_health = [&](const math::Fixed initial, const std::size_t stat) {
                auto raised = raise(initial, stat);
                const auto most = math::Fixed::from_raw(max_raised_health_raw);
                return bonuses[stat].raw() > 0 && (!raised || raised.value() > most)
                    ? core::Result<math::Fixed>::success(most) : raised;
            };
            const auto hull = raise_health(base->max_hull, 0);
            const auto shield = raise_health(base->max_shields, 3);
            const auto energy = raise(base->max_energy, 2);
            if (!hull || !shield || !energy) return Void::failure(!hull ? hull.error() : !shield ? shield.error() : energy.error());
            changed.max_hull = hull.value(); changed.max_shields = shield.value(); changed.max_energy = energy.value();
            const auto adjust = [adjustment](const math::Fixed current, const math::Fixed before, const math::Fixed after) {
                // WHE-18/19 (debug build): raising adds the delta; removing only clamps.
                const auto delta = adjustment == BonusAdjustment::gain ? after.raw() - before.raw()
                    : adjustment == BonusAdjustment::loss ? std::int64_t{0} : std::max<std::int64_t>(0, after.raw() - before.raw());
                return math::Fixed::from_raw(std::clamp(current.raw() + delta,
                    std::int64_t{0}, after.raw()));
            };
            // WNO-23/42: owner notifications update maxima before restoring percentages.
            // Use one rounded ratio, including the zero-shield case.
            const auto restore = [replacement](const math::Fixed current, const math::Fixed before, const math::Fixed after,
                const bool shields = false) {
                if (replacement) {
                    // Human supplies unity. A different AI type applies its own factor even if the maxima match.
                    math::Fixed scaled;
                    if (!math::try_multiply(current, shields ? replacement->shield : replacement->health, scaled)) return after;
                    return std::clamp(scaled, math::Fixed{}, after);
                }
                if (before.raw() <= 0 || after.raw() <= 0) return math::Fixed{};
                std::int64_t raw{};
                static_cast<void>(math::detail::rounded_divide_to_raw(math::detail::SignedWide::product(
                    std::clamp(current.raw(), std::int64_t{0}, before.raw()), after.raw()),
                    math::detail::from_u64(static_cast<std::uint64_t>(before.raw())), raw));
                return math::Fixed::from_raw(raw);
            };
            auto state = *unit.durability;
            state.hull = adjust(state.hull, old.max_hull, changed.max_hull);
            state.shields = adjust(state.shields, old.max_shields, changed.max_shields);
            if (adjustment == BonusAdjustment::ownership) {
                state.hull = restore(unit.durability->hull, old.max_hull, changed.max_hull);
                state.shields = restore(unit.durability->shields, old.max_shields, changed.max_shields, true);
            }
            state.energy = adjust(state.energy, old.max_energy, changed.max_energy);
            const auto ratio = math::divide(math::Fixed::from_raw(math::Fixed::scale + bonuses[0].raw()),
                math::Fixed::from_raw(math::Fixed::scale + unit.upgrade_bonuses[0].raw()));
            if (!ratio) return Void::failure(ratio.error());
            for (std::size_t index = 0; index < changed.hardpoints.size(); ++index) {
                const auto maximum = raise(base->hardpoints[index].max_health, 0);
                const auto current = math::multiply(state.hardpoints[index], ratio.value());
                if (!maximum || !current) return Void::failure(!maximum ? maximum.error() : current.error());
                changed.hardpoints[index].max_health = maximum.value();
                // WNO-42 restores object hull/shields; hardpoints keep notification arithmetic.
                // WTA-46: a transfer that rescales the owner's health restores them by percentage too.
                if (previous != nullptr && adjustment == BonusAdjustment::ownership && index < old.hardpoints.size()) {
                    state.hardpoints[index] = restore(state.hardpoints[index], old.hardpoints[index].max_health,
                        changed.hardpoints[index].max_health);
                    continue;
                }
                state.hardpoints[index] = adjustment == BonusAdjustment::gain
                    || ((adjustment == BonusAdjustment::legacy || adjustment == BonusAdjustment::ownership)
                        && bonuses[0] >= unit.upgrade_bonuses[0]) ? current.value()
                    : std::min(state.hardpoints[index], maximum.value());
            }
            unit.upgraded_durability = std::move(changed);
            unit.durability = std::move(state);
        }
        if (unit.abilities && unit.upgrade_bonuses[5] != bonuses[5]) unit.abilities->replan_due = true;
        unit.upgrade_bonuses = bonuses;
        return Void::success();
    }

ProductionCounts TacticalSession::Impl::production_counts(const PlayerId buyer, const TypeId type,
    const std::vector<PlayerEconomy>& accounts, const bool committed) const {
        ProductionCounts result;
        const auto buyer_binding = std::lower_bound(snapshot_players.begin(), snapshot_players.end(), buyer,
            [](const auto& player, const auto id) { return player.player_id < id; });
        for (const auto& player : setup.players) {
            if (!allied(player.player_id, buyer)) continue;
            const auto slot = ownership_slot(player.player_id, type);
            std::uint64_t current = 0;
            if (slot != ownership_keys.size()) {
                current = committed ? committed_ownership_counts[slot] : ownership_counts[slot];
                if (land) {
                    current += land->resident_count({player.player_id, type}, committed, completed_tick);
                    // Unrestricted options can query cold ownership scratch without a recount.
                    current -= std::min(current, land->direct_counts[slot].count(committed, completed_tick));
                }
            }
            auto has = current;
            std::uint64_t lifetime = 0;
            const auto account = std::find_if(accounts.begin(), accounts.end(),
                [&](const PlayerEconomy& ledger) { return ledger.player == player.player_id; });
            if (account != accounts.end()) {
                has += static_cast<std::uint64_t>(std::count_if(account->completed.begin(), account->completed.end(),
                    [type](const CompletedBuild& entry) { return entry.type == type; }));
                current = has + static_cast<std::uint64_t>(std::count(account->pool.begin(), account->pool.end(), type));
                if (land) current += land->transfer_count(*account, type, committed, completed_tick);
                for (const auto& queue : account->queues) {
                    const auto queued = static_cast<std::uint64_t>(std::count_if(queue.begin(), queue.end(),
                        [type](const QueueEntry& entry) { return entry.type == type; }));
                    current += queued;
                    result.queued_allies += queued;
                    if (player.player_id == buyer) result.queued_player += queued;
                }
                if (const auto built = account->lifetime.find(type); built != account->lifetime.end()) lifetime = built->second;
            }
            result.current_allies += current; result.lifetime_allies += lifetime;
            const auto owner_binding = std::lower_bound(snapshot_players.begin(), snapshot_players.end(), player.player_id,
                [](const auto& bound, const auto id) { return bound.player_id < id; });
            if (buyer_binding != snapshot_players.end() && buyer_binding->player_id == buyer && !buyer_binding->neutral
                && owner_binding != snapshot_players.end() && owner_binding->player_id == player.player_id
                && !owner_binding->neutral && owner_binding->team_id == buyer_binding->team_id) result.owned_allies += has;
            if (player.player_id == buyer) {
                result.owned_player = has; result.current_player = current; result.lifetime_player = lifetime;
            }
        }
        return result;
    }

std::vector<EconomyView> TacticalSession::Impl::economy_views(
    const std::vector<PlayerEconomy>& staged_ledgers, const std::map<EntityId, PopulationShare>& staged_shares) const {
        std::vector<EconomyView> views;
        views.reserve(staged_ledgers.size());
        for (const auto& ledger : staged_ledgers) {
            std::int64_t total = 0;
            for (const auto& [id, share] : staged_shares) {
                static_cast<void>(id);
                if (share.owner == ledger.player) total += share.share;
            }
            const auto* player = economy.player(ledger.player);
            views.push_back(EconomyView{ledger.player, ledger.credits, population_count(total, economy.population_allow_fraction),
                player != nullptr ? player->population_cap : 0U, ledger.queues, ledger.pool,
                ledger.pool_version, ledger.pool_additions, ledger.pool_addition_frame,
                ledger.completed, ledger.lifetime, ledger.tech_level, ledger.pool_tokens});
            views.back().special_weapons_enabled = special_weapons_enabled(ledger.player, staged_ledgers);
            views.back().campaign_extra_releases = ledger.campaign_extra_releases;
            views.back().reinforcement_blocked = std::binary_search(story_world.reinforcement_blocked.begin(),
                story_world.reinforcement_blocked.end(), ledger.player);
            if (setup.campaign) for (std::size_t index = 0; index < ledger.pool.size()
                && index < ledger.pool_tokens.size(); ++index) {
                const auto token = ledger.pool_tokens[index];
                const auto& reserves = setup.campaign->reserves;
                const auto found = std::lower_bound(reserves.begin(), reserves.end(), token,
                    [](const auto& row, const auto id) { return row.id < id; });
                if (found == reserves.end() || found->id != token || found->owner != ledger.player
                    || found->type != ledger.pool[index]) continue;
                views.back().reserves.push_back({token, found->type,
                    population_of(found->purchase_type != 0 ? found->purchase_type : found->type), found->restricted});
            }
        }
        return views;
    }

bool TacticalSession::Impl::allied(const PlayerId left, const PlayerId right) const {
        return players_allied(snapshot_players, left, right, &combat);
    }

bool TacticalSession::Impl::special_weapons_enabled(const PlayerId player,
    const std::vector<PlayerEconomy>& accounts, const UnitStage* live,
    const std::set<PlayerId>* staged_disabled) const {
    if (setup.match_policy && !setup.match_policy->allow_superweapons) return false;
    // WSW-07: outside skirmish (a campaign battle) every player may use special weapons unless the conflict planet is
    // destroyed, before the battle (the entry fact every campaign battle carries) or by this battle's tactical super weapon;
    // the unlocks and the hardpoint gate below are skirmish's.
    if (setup.campaign)
        return !setup.campaign->planet_destroyed && !tsw_world.planet_destroyed
            && !(setup.tsw && setup.tsw->conflict && setup.tsw->conflict->planet_destroyed);
    const auto& disabled = staged_disabled ? *staged_disabled : special_disabled_by_hardpoint;
    if (disabled.contains(player)) return false;
    // WSW-12/46: true modifiers belong to the held object. Removal/consumption
    // removes that exact source without erasing another owner's allied unlock.
    for (const auto& account : accounts) for (const auto& held : account.completed) {
        if (live && held.station != invalid_entity_id && live->find(held.station) == live->end()) continue;
        const auto* profile = economy.upgrade(held.type);
        if (!profile) continue;
        for (const auto& unlock : profile->special_unlocks)
            if (!unlock.reverse && (account.player == player || (unlock.all_allies && allied(account.player, player)))) return true;
    }
    // WBR-03: a live source's unlock reaches its owner, and its allies with Apply_To_All_Allies (already resolved).
    return std::binary_search(command_ledger.special_weapon_players.begin(), command_ledger.special_weapon_players.end(), player);
}

const Player* TacticalSession::Impl::player_of(const PlayerId id) const noexcept {
        const auto found = std::find_if(setup.players.begin(), setup.players.end(),
            [id](const Player& player) { return player.player_id == id; });
        return found != setup.players.end() ? &*found : nullptr;
    }

core::Result<void> TacticalSession::Impl::request_creation_defaults(const std::span<const EntityId> created,
    UnitStage& units, EconomyStage& stage, const std::uint64_t tick) {
    // FS-51/52; UFS-40: the batch has attached the supplied teams before their requests.
    std::vector<EntityId> queued(created.begin(), created.end());
    // Each request fills a team or creates one, and a born team container is itself requested, so data whose
    // container re-creates its own team type never runs out of requests. Bound the units this call may birth:
    // a fixed multiple of the creation batch (a stock team adds a handful per leader), so the chain ends the same
    // way on every worker count. Exceeding it refuses the creation with a diagnostic instead of looping.
    constexpr std::size_t births_per_created = 64;
    const std::size_t birth_limit = births_per_created * (created.size() + 1);
    const auto remember_births = [&](const EntityId first) -> core::Result<void> {
        for (auto id = first; id != invalid_entity_id && id != stage.next_id;
                id = id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : id + 1) {
            if (units.find(id) != units.end()) queued.push_back(id);
        }
        if (queued.size() - created.size() > birth_limit) return core::Result<void>::failure(detail::diagnostic(
            diagnostic_codes::resource_limit, "creation default chain exceeds its birth bound: an authored default "
            "replenishment keeps creating new teams"));
        return core::Result<void>::success();
    };
    for (std::size_t begin = 0; begin < queued.size();) {
        const auto end = queued.size();
        for (auto index = begin; index < end; ++index) {
            const auto id = queued[index];
            const auto found = units.find(id);
            const auto* profile = found != units.end() ? abilities.find(found->second.state.type_id) : nullptr;
            const auto slot = profile ? ability_slot(*profile, AbilityKind::replenish_wingmen) : std::nullopt;
            if (slot && profile->abilities[*slot].active_by_default) {
                const auto first = stage.next_id;
                const auto result = request_replenishment(id, units, stage, tick);
                if (auto bounded = remember_births(first); !bounded) return bounded;
                if (!result) return core::Result<void>::failure(result.error());
            }
        }
        for (auto index = begin; index < end; ++index) {
            const auto id = queued[index];
            const auto container = units.find(id);
            const auto* profile = container != units.end() ? abilities.find(container->second.state.type_id) : nullptr;
            if (!profile || profile->default_member_abilities.empty()) continue;
            const auto group = std::find_if(stage.squadrons.begin(), stage.squadrons.end(),
                [id](const Squadron& candidate) { return candidate.container == id; });
            if (group == stage.squadrons.end()) continue;
        const auto members = group->members;
        for (const auto& request : profile->default_member_abilities) {
            const AbilitySlot container_slot;
            const auto current = units.find(id);
            if (current == units.end() || !ability_ready(request, container_slot, ability_gate(current->second, tick), tick)) continue;
            const auto kind = request.kind;
                for (const auto member : members) {
                    const auto found = units.find(member);
                    const auto* member_profile = found != units.end() ? abilities.find(found->second.state.type_id) : nullptr;
                    const auto slot = member_profile ? ability_slot(*member_profile, kind) : std::nullopt;
                    if (!slot || !found->second.abilities) continue;
                    if (kind == AbilityKind::replenish_wingmen) {
                        const auto first = stage.next_id;
                        const auto result = request_replenishment(member, units, stage, tick);
                        if (auto bounded = remember_births(first); !bounded) return bounded;
                        if (!result) return core::Result<void>::failure(result.error());
                        if (result.value() != RejectReason::none) break;
                    } else {
                        auto& holder = found->second;
                        auto& state = holder.abilities->slots[*slot];
                        const auto result = activate_ability(member_profile->abilities[*slot], state, ability_gate(holder, tick), tick);
                        if (!result.changed) break;
                        holder.formation.reset();
                        holder.state.order = Order{OrderKind::stop, tick};
                        if (auto stopped = plan_order(holder, StopPayload{}, tick); !stopped) return stopped;
                    }
                }
            }
        }
        begin = end;
    }
    return core::Result<void>::success();
}

core::Result<RejectReason> TacticalSession::Impl::request_replenishment(const EntityId leader,
    UnitStage& units, EconomyStage& stage, const std::uint64_t tick) {
    const auto found = units.find(leader);
    const auto* profile = found != units.end() ? abilities.find(found->second.state.type_id) : nullptr;
    const auto slot = profile ? ability_slot(*profile, AbilityKind::replenish_wingmen) : std::nullopt;
    if (!profile || !slot || !found->second.abilities)
        return core::Result<RejectReason>::success(RejectReason::ability_unavailable);
    const auto& ability = profile->abilities[*slot];
    const auto& state = found->second.abilities->slots[*slot];
    if (!ability_ready(ability, state, ability_gate(found->second, tick), tick)
        || !motion.squadrons.find_squadron(ability.replenish_team))
        return core::Result<RejectReason>::success(RejectReason::ability_unavailable);
    const auto filled = replenish_wingmen(leader, ability.replenish_team, units, stage, tick);
    if (!filled) return core::Result<RejectReason>::failure(filled.error());
    // FS-52/WHE-63: a full team (nothing created) is a failed request that leaves the slot uncharged, so ordered
    // member dispatch stops there.
    if (!filled.value()) return core::Result<RejectReason>::success(RejectReason::ability_unavailable);
    auto& current = units.at(leader).abilities->slots[*slot];
    current.active = false;
    current.started_tick = tick;
    current.ready_tick = tick + ability.recharge_frames;
    return core::Result<RejectReason>::success(RejectReason::none);
}

core::Result<bool> TacticalSession::Impl::replenish_wingmen(const EntityId leader, const TypeId team,
    UnitStage& units, EconomyStage& stage, const std::uint64_t tick) {
    using Result = core::Result<bool>;
    const auto source = units.find(leader);
    const auto* profile = motion.squadrons.find_squadron(team);
    if (source == units.end() || profile == nullptr || profile->members.empty()) return Result::success(false);
    // UnitStage inserts into an ordered vector: births may invalidate the leader iterator.
    const auto source_state = source->second.state;
    const auto contains = [leader](const Squadron& group) {
        return std::find(group.members.begin(), group.members.end(), leader) != group.members.end();
    };
    auto replacement = std::find_if(stage.squadrons.begin(), stage.squadrons.end(), contains);
    const auto committed = std::find_if(squadrons.begin(), squadrons.end(), contains);
    const Squadron* parent = replacement != stage.squadrons.end() ? &*replacement
        : committed != squadrons.end() ? &*committed : nullptr;
    // A parentless craft's internal self-group is a locomotor adapter, not an authored team.
    if (parent && parent->container == leader && parent->members.size() == 1) parent = nullptr;
    Squadron next;
    if (parent) {
        next.container = parent->container;
        next.company = parent->company; // FL-23
        for (const auto id : parent->members) if (units.find(id) != units.end()) next.members.push_back(id);
        if (next.members.empty() || next.members.size() >= profile->members.size()) return Result::success(false);
    } else next.members = {leader};
    if (motion.squadrons.find_craft(source_state.type_id) && stage.crafts.find(leader) == stage.crafts.end()) {
        CraftState flight;
        const auto yaw = yaw_degrees(source_state.rotation);
        if (!yaw) return Result::failure(yaw.error());
        flight.yaw = yaw.value();
        stage.crafts[leader] = flight;
    }
    const auto transform = math::to_matrix(source_state.rotation, source_state.position);
    if (!transform) return Result::failure(transform.error());
    const auto append = [&](const std::size_t index) -> core::Result<void> {
        if (stage.next_id == invalid_entity_id) return core::Result<void>::failure(
            detail::diagnostic(diagnostic_codes::resource_limit, "wingman stable ID space exhausted"));
        const auto placed = math::transform_point(transform.value(), profile->offsets[index]);
        if (!placed) return core::Result<void>::failure(placed.error());
        const auto id = stage.next_id;
        UnitState state{id, profile->members[index], source_state.owner,
            placed.value(), source_state.rotation, {}};
        if (auto assigned = attribute_output(state, source_state.controller_seat); !assigned) return assigned;
        units.emplace(id, new_unit(state, tick));
        adjust_owned(state, true);
        if (motion.squadrons.find_craft(state.type_id)) {
            CraftState flight;
            const auto yaw = yaw_degrees(state.rotation);
            // Keep the same deterministic default as placed squadron members.
            flight.yaw = yaw ? yaw.value() : math::Fixed{};
            stage.crafts[id] = flight;
        }
        if (const auto share = stage.shares.find(leader); share != stage.shares.end()) stage.shares[id] = share->second;
        next.members.push_back(id);
        stage.next_id = id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : id + 1;
        return core::Result<void>::success();
    };
    if (!parent) {
        if (const auto share = stage.shares.find(leader); share != stage.shares.end())
            share->second.share /= static_cast<std::int64_t>(profile->members.size());
        // WHE-63: retain the leader; initial construction starts at authored index one.
        for (std::size_t index = 1; index < profile->members.size(); ++index)
            if (auto added = append(index); !added) return Result::failure(added.error());
        if (stage.next_id == invalid_entity_id) return Result::failure(
            detail::diagnostic(diagnostic_codes::resource_limit, "wingman team stable ID space exhausted"));
        next.container = stage.next_id;
        UnitState state{next.container, team, source_state.owner,
            source_state.position, math::identity_quat(), {}};
        if (auto assigned = attribute_output(state, source_state.controller_seat); !assigned)
            return Result::failure(assigned.error());
        units.emplace(next.container, new_unit(state, tick));
        adjust_owned(state, true);
        stage.next_id = next.container == std::numeric_limits<EntityId>::max() ? invalid_entity_id : next.container + 1;
        SquadronState order;
        order.container = next.container; order.squadron_type = team; order.anchor = state.position;
        stage.minds[next.container] = order;
    } else {
        // Existing members are retained; this is an authored type scan, not a missing-index scan.
        for (std::size_t index = 0; index < profile->members.size() && next.members.size() < profile->members.size(); ++index) {
            if (profile->members[index] == source_state.type_id) continue;
            if (auto added = append(index); !added) return Result::failure(added.error());
        }
    }
    if (auto mind = stage.minds.find(next.container); mind != stage.minds.end()) {
        auto& order = stage.minds.at(next.container);
        order.roster = next.members;
        if (order.mode != SquadronMode::idle) { order.approach = true; order.idle_cell.reset(); }
    }
    if (replacement != stage.squadrons.end()) *replacement = std::move(next);
    else stage.squadrons.push_back(std::move(next));
    return Result::success(true);
}

PlayerEconomy* TacticalSession::Impl::ledger_of(std::vector<PlayerEconomy>& staged_ledgers, const PlayerId id) const {
        const auto found = std::find_if(staged_ledgers.begin(), staged_ledgers.end(),
            [id](const PlayerEconomy& ledger) { return ledger.player == id; });
        return found != staged_ledgers.end() ? &*found : nullptr;
    }

const BuildOption* TacticalSession::Impl::build_option(const LiveUnit& station, const PlayerId buyer, const TypeId type) const {
        // #10887: a mobile type can carry its own menu. Its debug instance
        // must never become a paid producer, including on the creation tick.
        if (land && station.script_view && is_land_console_spawn(station.script_view->identity)) return nullptr;
        if (economy.disabled_types.contains(type)) return nullptr;
        if (land) if (const auto* seller = land->seller(station.state.type_id)) {
            if (std::any_of(seller->offers.begin(), seller->offers.end(),
                    [&](const auto& offer) { return offer.product.type == type; })) return nullptr;
        }
        if (!allied(station.state.owner, buyer)) return nullptr;
        const auto* owner = player_of(station.state.owner);
        if (owner == nullptr) return nullptr;
        const auto* menu = economy.menu(station.state.type_id, owner->faction_id);
        const auto* option = menu != nullptr ? menu->find(type) : nullptr;
        const auto* upgrade = economy.upgrade(type);
        // WPR-22. Once the higher block replaces the previous object, the
        // current count alone would offer the retired tier again.
        if (setup.domain == BattleDomain::land && !setup.campaign && upgrade && !upgrade->ability_enables.empty()
            && redundant_land_research(economy, ledgers, type, buyer, station.state.owner,
                [&](PlayerId left, PlayerId right) { return allied(left, right); })) return nullptr;
        if (upgrade != nullptr && upgrade->level_up && menu != nullptr
            && economy.disabled_types.contains(menu->next_level)) return nullptr;
        const auto* capture = economy.pads.point(station.state.type_id);
        if (setup.domain == BattleDomain::land && !setup.campaign && option) {
            // Held battlefield research is the only supported command profile on a land card.
            const auto& rows = economy.command_bonuses;
            const auto row = std::lower_bound(rows.begin(), rows.end(), type,
                [](const auto& entry, TypeId id) { return entry.type < id; });
            if (row != rows.end() && row->type == type && (upgrade || option->kind == BuildKind::upgrade)) {
                if (option->kind != BuildKind::upgrade || option->queue != BuildQueue::upgrades
                    || option->requirements.current_allies != 1U) return nullptr;
                // WPR-33 / LR5-10 / LBS-04. Deployment and base shields use the producer's normal prerequisites.
                // Only Secure Area requires an owned, eligible capture point.
                if (!economy.deploy_upgrade(type) && !economy.base_shield_upgrade(type)
                    && (!economy.capture_upgrade(type) || !capture || !capture->captures
                        || buyer != station.state.owner || !owner->commandable() || capture->radius.raw() <= 0
                        || !std::binary_search(capture->affiliation.begin(), capture->affiliation.end(),
                            owner->faction_id))) return nullptr;
            } else if (capture && !capture->build_pad && option->kind == BuildKind::upgrade
                && (!upgrade || (!upgrade->increments_tech && upgrade->bonuses.empty()
                    && upgrade->income_modifiers.empty() && upgrade->ability_enables.empty()))) return nullptr;
        }
        // A station's queue makes no capture point, and on land no pad. In space it may make a ship that carries the
        // build-pad behaviour (LC-92).
        const auto* product = economy.pads.point(type);
        const bool no_product = product != nullptr && (product->captures || setup.domain != BattleDomain::space);
        // WBP-33: capture ownership does not make an ordinary producer a construction pad.
        return menu != nullptr && menu->station_producer && (capture == nullptr || !capture->build_pad)
            && economy.pads.child(station.state.type_id) == nullptr && economy.pads.child(type) == nullptr
            && !no_product
            && option != nullptr && option->kind != BuildKind::structure && option->available ? option : nullptr;
    }

std::uint32_t TacticalSession::Impl::population_of(const TypeId type) const noexcept {
        if (economy.campaign) {
            const auto found = std::lower_bound(economy.campaign_population.begin(), economy.campaign_population.end(), type,
                [](const auto& row, const auto id) { return row.first < id; });
            return found != economy.campaign_population.end() && found->first == type ? found->second : 0;
        }
        for (const auto& menu : economy.menus) {
            if (const auto* option = menu.find(type)) return option->population;
        }
        return 0;
    }

core::Result<std::optional<math::Vec3>> TacticalSession::Impl::obey_rules_point(const PlayerId owner, const TypeId type,
    const math::Vec3& requested, const UnitStage& staged, const std::uint64_t tick, std::uint32_t& attempt,
    const std::uint32_t rings) const {
        using Point = core::Result<std::optional<math::Vec3>>;
        if (attempt == 0) {
            // SAE-10 / debug build: a requested point inside a non-allied prevention circle starts at radius 1000.
            for (const auto& [id, unit] : staged) {
                static_cast<void>(id);
                const auto* prevention = economy.prevention_of(unit.state.type_id);
                if (prevention != nullptr && !allied(unit.state.owner, owner)
                    && reinforcement_prevention_blocks(unit.state.position, prevention->radius, requested)) {
                    attempt = 11;
                    break;
                }
            }
        }
        // The debug build turns its ring from the owner's arrival facing; a side without an economy account faces 0.
        const auto* account = economy.player(owner);
        const auto yaw = account != nullptr ? account->reinforcement_yaw : math::Fixed{};
        for (std::uint32_t ring = 0; ring < rings; ++ring) {
            const auto count = attempt == 0 ? 1U : 10U;
            for (std::uint32_t angle = 0; angle < count; ++angle) {
                const auto candidate = reinforcement_search_candidate(requested, attempt + angle, yaw, economy.bounds);
                if (!candidate) return Point::success(std::nullopt);
                const auto valid = placement_valid(owner, type, *candidate, staged, tick + 1, nullptr, nullptr, nullptr, yaw);
                if (!valid) return Point::failure(valid.error());
                if (valid.value()) return Point::success(*candidate);
            }
            attempt = attempt == 0 ? 1U : attempt + 10U;
        }
        return Point::success(std::nullopt);
    }

core::Result<math::Vec3> TacticalSession::Impl::departure_step(const UnitState& unit) const {
        const auto direction = facing_direction(unit.rotation);
        if (!direction) return core::Result<math::Vec3>::failure(direction.error());
        auto step = default_flight_step;
        if (const auto* owner = player_of(unit.owner); owner != nullptr) {
            const auto row = std::lower_bound(economy.faction_flight_steps.begin(), economy.faction_flight_steps.end(),
                owner->faction_id, [](const auto& entry, const FactionId id) { return entry.first < id; });
            if (row != economy.faction_flight_steps.end() && row->first == owner->faction_id) step = row->second;
        }
        auto position = unit.position;
        math::Fixed x, y;
        if (!math::try_multiply(direction.value().x, step, x) || !math::try_multiply(direction.value().y, step, y)
            || !math::try_add(position.x, x, position.x) || !math::try_add(position.y, y, position.y))
            return core::Result<math::Vec3>::failure(detail::diagnostic(diagnostic_codes::worker_failure, "departure flight is out of range"));
        return core::Result<math::Vec3>::success(position);
}

core::Result<bool> TacticalSession::Impl::placement_valid(const PlayerId player, const TypeId type, const math::Vec3& point,
    const UnitStage& staged, const std::uint64_t tick,
    const CollisionWorld* collisions, TacticalSession::PlacementWork* work,
    const std::vector<UnitState>* prevention_units, const std::optional<math::Fixed> facing_yaw) const {
        using Valid = core::Result<bool>;
        const auto* issuer = player_of(player);
        if (issuer == nullptr) return Valid::success(false);
        const auto index = static_cast<std::size_t>(issuer - setup.players.data());
        if (fog && !fog->revealed(index, point)) {
            if (work != nullptr) ++work->rejections[0];
            return Valid::success(false);
        }
        const auto prevents = [&](const UnitState& unit) {
            const auto* prevention = economy.prevention_of(unit.type_id);
            return !allied(unit.owner, player) && prevention != nullptr
                && reinforcement_prevention_blocks(unit.position, prevention->radius, point);
        };
        bool prevented = false;
        if (prevention_units != nullptr) {
            prevented = std::any_of(prevention_units->begin(), prevention_units->end(), prevents);
        } else {
            for (const auto& [id, unit] : staged) {
                static_cast<void>(id);
                if (prevents(unit.state)) { prevented = true; break; }
            }
        }
        if (prevented) {
            if (work != nullptr) ++work->rejections[1];
            return Valid::success(false);
        }
        // WR-21..24: fog, prevention, bounds, then the type/layer bypasses.
        if (!reinforcement_inside_bounds(economy.bounds, point)) {
            if (work != nullptr) ++work->rejections[2];
            return Valid::success(false);
        }
        if (type == 0) return Valid::success(true);
        const auto* hero = economy.hero(type);
        const auto deployed = hero != nullptr ? hero->deployed : type;
        // WHE-SQ-02: a solo fighter's internal flight group is not a team placement box.
        const auto* squadron = motion.squadrons.find_craft(deployed) == nullptr
            ? motion.squadrons.find_squadron(deployed) : nullptr;
        const auto* own = motion.footprint(deployed);
        const auto layer = own != nullptr ? own->layer : SpaceLayer::none;
        if ((squadron == nullptr && layer == SpaceLayer::none) || !motion.avoidance) return Valid::success(true);
        const auto selected = dynamic_layer_index(layer == SpaceLayer::none ? SpaceLayer::corvette : layer);
        if (!selected) return Valid::success(true);
        math::Fixed x_extent = own != nullptr ? own->x_extent : math::Fixed{};
        math::Fixed y_extent = own != nullptr ? own->y_extent : math::Fixed{};
        if (squadron != nullptr && layer == SpaceLayer::none) {
            // WR-26: independent rectangular formation extents, in authored axes.
            for (std::size_t member = 0; member < squadron->members.size(); ++member) {
                const auto* craft = motion.squadrons.find_craft(squadron->members[member]);
                const auto half = craft ? craft->arrival_extents : math::Vec2{};
                const auto& offset = squadron->offsets[member];
                x_extent = std::max(x_extent, math::Fixed::from_raw(std::abs(offset.x.raw()) + half.x.raw()));
                y_extent = std::max(y_extent, math::Fixed::from_raw(std::abs(offset.y.raw()) + half.y.raw()));
            }
        }
        // Preview queries build a private prediction view; authoritative commands reuse the
        // tick's staged tracking views. This work runs on demand, never in a per-entity tick phase.
        Tracking preview;
        CollisionWorld private_world;
        if (collisions == nullptr) {
            preview.frame = tick;
            preview.interval = motion.avoidance->tracking_interval;
            // WR-25: only windows intersecting the 115-frame query can affect its verdict.
            // Roll the tracking anchor to the query frame, retaining the layer's window boundaries.
            const auto anchor = rolled_start(tracking_anchor[*selected], tick, preview.interval);
            const auto frames = tick - anchor + arrival_sweep_frames;
            preview.windows = std::min(motion.avoidance->tracking_windows,
                static_cast<std::uint32_t>((frames + preview.interval - 1) / preview.interval));
            preview.current_start.fill(tick);
            preview.current_start[*selected] = anchor;
            for (const auto& [id, arrival] : arrivals) {
                static_cast<void>(arrival);
                preview.suspended.insert(id);
            }
            for (const auto& [id, unit] : staged) {
                const auto* footprint = held_footprint(motion, unit.state.type_id);
                if (!unit.motion || arrivals.contains(id) || footprint == nullptr
                    || dynamic_layer_index(footprint->layer) != selected) continue;
                auto yaw = yaw_degrees(unit.state.rotation);
                if (!yaw) return Valid::failure(yaw.error());
                auto samples = sample_windows(*unit.motion, anchor, preview.interval, preview.windows, unit.state.position, yaw.value());
                if (!samples) return Valid::failure(samples.error());
                if (work != nullptr) work->predictions += samples.value().size();
                preview.samples.emplace(id, TrackSamples{std::move(samples).value(), {}});
            }
            if (auto built = ensure_view(preview, motion, staged, {}, *selected); !built) return Valid::failure(built.error());
            if (auto built = ensure_statics(preview, motion, staged); !built) return Valid::failure(built.error());
            private_world.interval = preview.interval;
            private_world.layers[*selected] = &*preview.views[*selected];
            private_world.statics = &*preview.statics;
            collisions = &private_world;
        }
        if (collisions->layers[*selected] == nullptr) return Valid::success(true); // WR-24
        // The sweep runs back along the arrival facing: the one given (an obeying script creation passes its owner's, 0 for a
        // side without an economy account, TL-20), else the owner's account's; with neither there is no arrival.
        const auto* player_rules = economy.player(player);
        if (player_rules == nullptr && !facing_yaw) return Valid::success(false);
        auto direction = planar_direction(facing_yaw ? *facing_yaw : player_rules->reinforcement_yaw);
        if (!direction) return Valid::failure(direction.error());
        auto dx = math::multiply(direction.value().x, economy.collision_distance);
        auto dy = math::multiply(direction.value().y, economy.collision_distance);
        if (!dx) return Valid::failure(dx.error());
        if (!dy) return Valid::failure(dy.error());
        // WR-25: sweep back along facing, from this frame through frame + 115.
        LinearQuery query;
        query.start = {math::Fixed::from_raw(point.x.raw() - dx.value().raw()), math::Fixed::from_raw(point.y.raw() - dy.value().raw())};
        query.end = {point.x, point.y};
        query.start_frame = math::Fixed::from_raw(static_cast<std::int64_t>(tick) * math::Fixed::scale);
        query.end_frame = math::Fixed::from_raw(static_cast<std::int64_t>(tick + arrival_sweep_frames) * math::Fixed::scale);
        query.facing = {direction.value().x, direction.value().y};
        query.x_extent = x_extent;
        query.y_extent = y_extent;
        std::vector<EntityId> ignored;
        if (squadron != nullptr && layer == SpaceLayer::none) {
            // WR-27: resolved corvette objects and unresolved IDs do not reject a layer-less
            // squadron. Filter IDs before the query so an ignored first hit cannot mask a blocker.
            for (const auto& window : collisions->layers[*selected]->windows) {
                for (const auto& leaf : window) {
                    const auto found = staged.find(leaf.entity);
                    const auto* footprint = found != staged.end() ? motion.footprint(found->second.state.type_id) : nullptr;
                    if (footprint == nullptr || footprint->layer == SpaceLayer::corvette) ignored.push_back(leaf.entity);
                }
            }
            std::sort(ignored.begin(), ignored.end());
            ignored.erase(std::unique(ignored.begin(), ignored.end()), ignored.end());
            query.ignore_group = ignored;
        }
        if (work != nullptr) ++work->collision_queries;
        auto dynamic = find_linear_collision(*collisions->layers[*selected], collisions->interval, query);
        if (!dynamic) return Valid::failure(dynamic.error());
        if (dynamic.value() != 0) {
            if (work != nullptr) ++work->rejections[3];
            return Valid::success(false);
        }
        query.ignore_group = {}; // WR-28: every static collision rejects.
        if (collisions->statics != nullptr) {
            if (work != nullptr) ++work->collision_queries;
            auto statics = find_static_collision(*collisions->statics, query);
            if (!statics) return Valid::failure(statics.error());
            if (statics.value() != 0) {
                if (work != nullptr) ++work->rejections[4];
                return Valid::success(false);
            }
        }
        return Valid::success(true);
    }

core::Result<void> TacticalSession::Impl::block_placement(const UnitState& unit, std::vector<PlacementBox>& blockers) const {
        using Void = core::Result<void>;
        const auto* footprint = economy.footprint_of(unit.type_id);
        if (footprint == nullptr || !footprint->box) return Void::success();
        // The heading of the rotated +X axis in degrees: x' = 1 - 2(y^2 + z^2), y' = 2(xy + wz).
        const auto& q = unit.rotation;
        const auto yy = math::multiply(q.y, q.y);
        const auto zz = math::multiply(q.z, q.z);
        const auto xy = math::multiply(q.x, q.y);
        const auto wz = math::multiply(q.w, q.z);
        if (!yy || !zz || !xy || !wz) return Void::failure(detail::diagnostic(diagnostic_codes::worker_failure, "arrival blocker heading"));
        const auto one = math::Fixed::from_raw(math::Fixed::scale);
        const auto heading_x = math::Fixed::from_raw(one.raw() - 2 * (yy.value().raw() + zz.value().raw()));
        const auto heading_y = math::Fixed::from_raw(2 * (xy.value().raw() + wz.value().raw()));
        // A craft pitched through the vertical has no planar heading. Place its box unturned to
        // keep the arrival search defined; the retail facing in this case remains unverified.
        math::Fixed heading{};
        if (heading_x.raw() != 0 || heading_y.raw() != 0) {
            const auto turns = math::atan2_turn(heading_y, heading_x);
            if (!turns) return Void::failure(turns.error());
            const auto degrees = math::multiply(turns.value(), math::Fixed::from_raw(360 * math::Fixed::scale));
            if (!degrees) return Void::failure(degrees.error());
            heading = degrees.value();
        }
        auto bounds = blocker_bounds(*footprint->box, unit.position, heading);
        if (!bounds) return Void::failure(bounds.error());
        blockers.push_back(bounds.value());
        return Void::success();
    }

namespace {

std::optional<core::Result<void>> execute_economy_transfers(auto& impl, const PlayerCommand& command, const std::uint64_t tick,
    auto& staged, auto& stage, std::vector<Event>& events, PlayerEconomy* ledger, const std::optional<EconomyPlayer>& player, auto& finish) {
    using Void = core::Result<void>;
    const auto issuer = command.key.player_id;
    if (const auto* release = std::get_if<CampaignCreditReleasePayload>(&command.payload)) {
        if (!impl.economy.campaign || !player->ai || !player->strategic_credits)
            return finish(RejectReason::cannot_produce);
        const auto remaining = math::subtract(*player->strategic_credits, ledger->campaign_extra_releases);
        if (!remaining) return Void::failure(remaining.error());
        auto amount = release->request.raw() < 0 ? remaining.value() : std::min(release->request, remaining.value());
        if (player->credit_cap) {
            const auto headroom = math::subtract(*player->credit_cap, std::min(ledger->credits, *player->credit_cap));
            if (!headroom) return Void::failure(headroom.error());
            amount = std::min(amount, headroom.value());
        }
        const auto balance = math::add(ledger->credits, amount);
        const auto extra = math::add(ledger->campaign_extra_releases, amount);
        if (!balance || !extra) return Void::failure(!balance ? balance.error() : extra.error());
        // WGA-54 is a transfer: track only admitted credits, preserving any cap-blocked balance.
        ledger->credits = balance.value();
        ledger->campaign_extra_releases = extra.value();
        return finish(RejectReason::none);
    }
    if (std::holds_alternative<PadSellPayload>(command.payload)) {
        const auto sold = staged.find(command.units.front());
        if (sold == staged.end() || (sold->second.durability && sold->second.durability->hull.raw() <= 0)) {
            return finish(RejectReason::unit_not_live);
        }
        const auto& unit = sold->second.state;
        if (unit.owner != issuer) return finish(RejectReason::unit_not_owned);
        if (impl.land && sold->second.script_view && is_land_console_spawn(sold->second.script_view->identity))
            return finish(RejectReason::cannot_produce);
        const auto* sale = impl.economy.pad_sale(unit.type_id);
        auto parent = std::find_if(stage.pads.begin(), stage.pads.end(),
            [&](const auto& entry) { return entry.second.constructed == unit.entity_id; });
        const auto* parent_state = parent != stage.pads.end() ? &parent->second : nullptr;
        math::Fixed price;
        EntityId parent_id{};
        if (parent != stage.pads.end()) {
            parent_id = parent->first;
            const auto live_parent = staged.find(parent_id);
            const auto* owner = impl.player_of(unit.owner);
            const auto* seller = impl.land && live_parent != staged.end()
                ? impl.land->seller(live_parent->second.state.type_id) : nullptr;
            if (seller) {
                const auto* offer = owner ? session_detail::LandSession::result_offer(*seller, owner->faction_id, unit.type_id)
                                          : nullptr;
                if (!offer || !offer->sale || player->ai || !owner->commandable() || command.origin == CommandOrigin::engine
                    || !impl.land->build_site(live_parent->second.state)
                    || session_detail::controller_admission(impl.setup, command, unit) != RejectReason::none)
                    return finish(RejectReason::cannot_produce);
                sale = &*offer->sale;
                price = offer->product.price;
            } else if (live_parent != staged.end() && owner != nullptr) {
                if (const auto* menu = impl.economy.menu(live_parent->second.state.type_id, owner->faction_id)) {
                    for (const auto& option : menu->options) {
                        const auto* child = impl.economy.pads.child(option.type);
                        if (!child || child->constructed != unit.type_id) continue;
                        price = impl.setup.campaign ? child->price : option.price;
                        break;
                    }
                }
            }
        } else if (impl.land && !impl.land->content.builder_sellers.empty()
                   && std::binary_search(impl.land->dynamic_children.begin(),
                       impl.land->dynamic_children.end(), unit.entity_id)) {
            // Neither an unfinished site nor a detached result has a sale builder.
            return finish(RejectReason::cannot_produce);
        }
        if (!pad_sale_permission(issuer, unit.owner, sale != nullptr, parent_state))
            return finish(RejectReason::cannot_produce);
        // WBP-31: current-mode UC price, independent of health and any adjusted debit.
        math::Fixed refund;
        const auto amount = math::multiply(price, sale->percentage);
        if (!amount) return Void::failure(amount.error());
        if (amount.value().raw() > 0) {
            const auto whole = amount.value().raw() / math::Fixed::scale
                + (amount.value().raw() % math::Fixed::scale >= math::Fixed::scale / 2 ? 1 : 0);
            const auto rounded = math::Fixed::from_integer(whole);
            if (!rounded) return Void::failure(rounded.error());
            refund = rounded.value();
        }
        const auto balance = change_credits(*ledger, *player, refund);
        if (!balance) return Void::failure(balance.error());
        // WBP-32: detach before removal, without the killed-child route or respawn.
        if (parent != stage.pads.end()) {
            stage.pad_stage.touch(parent_id);
            parent->second.constructed = invalid_entity_id;
        }
        const auto id = unit.entity_id;
        impl.adjust_owned(unit, false);
        staged.erase(sold);
        stage.shares.erase(id);
        stage.arrivals.erase(id);
        std::erase_if(stage.earners, [id](const auto& source) { return source.first == id; });
        events.push_back(Event{tick, EventKind::pad_structure_sold, issuer, parent_id, id});
        return finish(RejectReason::none);
    }
    if (const auto* debit = std::get_if<AiReservationDebitPayload>(&command.payload)) {
        if (debit->amount.raw() <= 0) return finish(RejectReason::cannot_produce);
        // WGA-100 (#10144): a script may debit any player. A human's debit takes what is left when the wallet shrank
        // since the script asked; an AI reservation still needs the whole amount (WAS-25).
        if (player->ai && ledger->credits < debit->amount) return finish(RejectReason::insufficient_credits);
        const auto balance = change_credits(*ledger, *player, math::Fixed::from_raw(-debit->amount.raw()));
        if (!balance) return Void::failure(balance.error());
        return finish(RejectReason::none);
    }
    if (const auto* debit = std::get_if<ScriptDebitPayload>(&command.payload)) {
        // WGA-100 (#10169): a script debits any player at once and the balance stops at zero.
        if (debit->amount.raw() <= 0) return finish(RejectReason::cannot_produce);
        const auto taken = std::min(ledger->credits.raw(), debit->amount.raw());
        if (taken > 0) {
            const auto balance = change_credits(*ledger, *player, math::Fixed::from_raw(-taken));
            if (!balance) return Void::failure(balance.error());
        }
        return finish(RejectReason::none);
    }
    if (const auto* grant = std::get_if<CreditGrantPayload>(&command.payload)) {
        if (grant->amount.raw() <= 0) return finish(RejectReason::cannot_produce);
        const auto balance = change_credits(*ledger, *player, grant->amount);
        if (!balance) return Void::failure(balance.error());
        return finish(RejectReason::none);
    }
    return std::nullopt;
}

// Read only the requested hosts and points. The menu sees committed components,
// while debit sees the staged units before this frame's capture service.
enum class ResearchRole { host, seller, target };
std::optional<Identity> research_identity(const auto& impl, const UnitStage* staged, EntityId id, ResearchRole role) {
    const auto blocked = [role](const ScriptViewState& flags) {
        return (role == ResearchRole::seller && (flags.hidden || flags.unselectable))
            || (role == ResearchRole::target && flags.capture_disable_count);
    };
    if (staged) {
        const auto found = staged->find(id);
        if (found == staged->end()) return std::nullopt;
        const auto& unit = found->second;
        const Identity identity{unit.state.type_id, unit.state.owner};
        if (unit.durability && unit.durability->hull.raw() <= 0) return std::nullopt;
        if (unit.script_view && blocked(*unit.script_view)) return std::nullopt;
        return identity;
    }
    const auto found = impl.handles.find(id);
    if (found == impl.handles.end()) return std::nullopt;
    const auto* health = impl.registry.template try_get<Health>(found->second);
    if (health && health->value.hull.raw() <= 0) return std::nullopt;
    const auto* view = impl.registry.template try_get<ScriptView>(found->second);
    if (view && blocked(view->value)) return std::nullopt;
    return impl.registry.template get<Identity>(found->second);
}

// The seller and a target may be two instances of the same type.
bool usable_capture_research(const auto& impl, const UnitStage* staged, const auto& stage,
    const CommandBonusProfile& capture, const EntityId station, const PlayerId buyer,
    const std::span<const TypeId> pending_buys) {
    constexpr auto queue = static_cast<std::size_t>(BuildQueue::upgrades);
    const bool pending_capture = std::any_of(stage.ledgers.begin(), stage.ledgers.end(), [&](const auto& account) {
        return std::any_of(account.queues[queue].begin(), account.queues[queue].end(),
            [&](const auto& entry) { return impl.economy.capture_upgrade(entry.type) != nullptr; });
    });
    for (const auto& recipient : impl.setup.players) {
        if (!recipient.commandable() || (capture.all_allies ? !impl.allied(buyer, recipient.player_id)
                                                            : buyer != recipient.player_id)) continue;
        // WBR-02 keeps the signed maximum of nonzero entries. In an
        // occupied category a new negative delta can only tie or slow the
        // claim. Check live contributors with the ledger's recipient rule
        // before treating the candidate as an additional category.
        const auto affects = [&](const CommandBonusProfile& row, PlayerId player) {
            return row.all_allies ? impl.allied(player, recipient.player_id) : player == recipient.player_id;
        };
        const auto covered = [&](std::uint32_t category) {
            for (const auto& source : impl.command_ledger.sources) {
                const auto& row = impl.economy.command_bonuses[source.profile];
                if (!row.battlefield || !row.capture_delta.raw() || row.bonus.stacking_category != category) continue;
                const auto host = research_identity(impl, staged, source.host, ResearchRole::host);
                if (host && affects(row, host->owner)) return true;
            }
            for (const auto& account : stage.ledgers) for (const auto& held : account.completed) {
                if (held.script_identity) continue;
                const auto* row = impl.economy.capture_upgrade(held.type);
                if (row && row->bonus.stacking_category == category && affects(*row, account.player)) return true;
            }
            return false;
        };
        if (covered(capture.bonus.stacking_category)) continue;
        const auto& totals = impl.command_ledger.capture_adjustments;
        const auto prior = std::lower_bound(totals.begin(), totals.end(), recipient.player_id,
            [](const auto& entry, PlayerId id) { return entry.first < id; });
        const auto current = prior != totals.end() && prior->first == recipient.player_id ? prior->second : math::Fixed{};
        // Reserve other cards before charging. A different category can
        // already reduce every eligible point to one service.
        auto reserved = current;
        bool duplicate = false;
        if (pending_capture || !pending_buys.empty()) for (const auto category : impl.bonus_categories) {
            math::Fixed pending{};
            const auto reserve = [&](TypeId type, PlayerId player) {
                const auto* row = impl.economy.capture_upgrade(type);
                if (!row || row->bonus.stacking_category != category || !affects(*row, player)) return;
                if (!pending.raw() || pending < row->capture_delta) pending = row->capture_delta;
            };
            for (const auto& account : stage.ledgers)
                for (const auto& entry : account.queues[queue]) reserve(entry.type, account.player);
            // The local query also sees buys waiting for handoff. Debit only
            // considers orders already accepted into the staged queues.
            for (const auto type : pending_buys) reserve(type, buyer);
            if (!pending.raw()) continue;
            if (category == capture.bonus.stacking_category) { duplicate = true; break; }
            if (covered(category)) continue;
            const auto sum = math::add(reserved, pending);
            if (!sum) return false;
            reserved = std::max(sum.value(), player_modifier_floor);
        }
        if (duplicate) continue;
        for (const auto& [id, pad] : stage.pads) {
            if (id == station || pad.constructed || pad.under_construction) continue;
            const auto unit = research_identity(impl, staged, id, ResearchRole::target);
            if (!unit || impl.allied(recipient.player_id, unit->owner)) continue;
            const auto* point = impl.economy.pads.point(unit->type_id);
            if (point && capture_time_improves(*point, recipient.faction_id, capture.capture_delta, current)
                && (reserved == current || capture_time_improves(*point, recipient.faction_id, capture.capture_delta, reserved)))
                return true;
        }
    }
    return false;
}

bool land_research_allowed(const auto& impl, const UnitStage* staged, const auto& stage,
    const EntityId station, const PlayerId buyer, const BuildOption& option,
    const std::span<const TypeId> pending_buys = {}) {
    const auto seller = research_identity(impl, staged, station, ResearchRole::seller);
    if (!seller || redundant_land_research(impl.economy, stage.ledgers, option.type, buyer, seller->owner,
            [&](PlayerId left, PlayerId right) { return impl.allied(left, right); })) return false;
    const auto* card = impl.economy.upgrade(option.type);
    // WRB-05: product limits use object IDs, but enabling a handler twice
    // on the same bodies still grants just one block. Compare the resolved
    // switch at admission so either product can be the first purchase.
    if (card && card->ability_enables.size() == 1 && card->ability_enables.front().all_allies) {
        enum class Coverage { none, alias, blocked };
        const auto coverage = [&](const UpgradeProfile& wanted) {
            bool alias = false;
            const auto reserved = [&](TypeId type) {
                if (type == wanted.type) return true;
                const auto* other = impl.economy.upgrade(type);
                if (other && other->ability_enables == wanted.ability_enables) alias = true;
                return false;
            };
            for (const auto type : pending_buys) if (reserved(type)) return Coverage::blocked;
            for (const auto& account : stage.ledgers) {
                if (!impl.allied(buyer, account.player)) continue;
                for (const auto& entry : account.queues[static_cast<std::size_t>(BuildQueue::upgrades)])
                    if (reserved(entry.type)) return Coverage::blocked;
                for (const auto& held : account.completed) {
                    if (held.type == wanted.type) return Coverage::blocked;
                    const auto* active = impl.economy.upgrade(held.type);
                    if (!active) continue;
                    if (active->ability_enables == wanted.ability_enables) alias = true;
                    if (!active->removes_previous) continue;
                    const auto* retired = impl.economy.upgrade(active->removes_previous);
                    if (retired && retired->ability_enables == wanted.ability_enables) return Coverage::blocked;
                }
            }
            return alias ? Coverage::alias : Coverage::none;
        };
        const auto existing = coverage(*card);
        if (existing == Coverage::blocked) return false;
        if (existing == Coverage::alias) {
            // WPR-22: only the named lower object can unlock a replacement.
            // Binding already disables tiers that fail to improve the block.
            const auto* owner = impl.player_of(seller->owner);
            const auto* menu = owner ? impl.economy.menu(seller->type_id, owner->faction_id) : nullptr;
            const auto successor = [&](const BuildOption& next) {
                if (!next.available || next.kind != BuildKind::upgrade || next.queue != BuildQueue::upgrades
                    || next.type == option.type || impl.economy.disabled_types.contains(next.type)) return false;
                const auto& required = next.requirements.prerequisites;
                if (std::find(required.begin(), required.end(), option.type) == required.end()) return false;
                const auto* upper = impl.economy.upgrade(next.type);
                return upper && upper->removes_previous == option.type && upper->ability_enables.size() == 1
                    && upper->ability_enables.front().all_allies && upper->ability_enables != card->ability_enables
                    && coverage(*upper) == Coverage::none;
            };
            if (!menu || std::none_of(menu->options.begin(), menu->options.end(), successor)) return false;
        }
    }
    // LC-108. Only a complete, effective recharge card may reach the queue.
    if (card && std::any_of(card->bonuses.begin(), card->bonuses.end(),
            [](const auto& bonus) { return bonus.ability_recharge.raw() != 0; })) {
        const auto& bonus = card->bonuses.front();
        if (card->bonuses.size() != 1 || bonus.percentages != CombatBonuses{}
            || bonus.ability_recharge.raw() >= 0 || bonus.ability_recharge.raw() <= -math::Fixed::scale
            || card->increments_tech || card->level_up || !card->income_modifiers.empty() || !card->stealth_duration.empty()
            || !card->ability_enables.empty() || !card->special_unlocks.empty() || card->consume_after_special_fire
            || !card->bounties.empty() || impl.economy.earner_stream(option.type)
            || !impl.land || !impl.land->content.ability_effects) return false;
        const auto* previous = impl.economy.upgrade(card->removes_previous);
        const auto benefits = [&](TypeId type) {
            if (type == seller->type_id) return false;
            if (previous && std::any_of(previous->bonuses.begin(), previous->bonuses.end(), [&](const auto& prior) {
                    return prior.ability_recharge == bonus.ability_recharge
                        && std::binary_search(prior.applicable.begin(), prior.applicable.end(), type);
                })) return false;
            const auto* target = impl.abilities.find(type);
            return target && std::any_of(target->abilities.begin(), target->abilities.end(), [&](const auto& ability) {
                return land_recharge_improves_timer(ability, *impl.land->content.ability_effects, bonus.ability_recharge);
            });
        };
        if (std::none_of(bonus.applicable.begin(), bonus.applicable.end(), benefits)) return false;
    }
    const auto* capture = impl.economy.capture_upgrade(option.type);
    if (!impl.economy.pads.point(seller->type_id)) return !capture;
    const auto slot = stage.pads.find(station);
    if (slot == stage.pads.end() || slot->second.constructed || slot->second.under_construction) return false;
    return !capture || usable_capture_research(impl, staged, stage, *capture, station, buyer, pending_buys);
}

std::optional<core::Result<void>> execute_economy_production(auto& impl, const PlayerCommand& command, const std::uint64_t tick,
    auto& staged, auto& stage, std::vector<Event>& events, Event& event, PlayerEconomy* ledger, const std::optional<EconomyPlayer>& player, auto& finish,
    const bool executing_pad) {
    using Void = core::Result<void>;
    const auto issuer = command.key.player_id;
    if (const auto* build = std::get_if<PadBuildPayload>(&command.payload)) {
        const auto pad = staged.find(command.units.front());
        if (pad == staged.end() || (pad->second.durability && pad->second.durability->hull.raw() <= 0)) {
            return finish(RejectReason::unit_not_live);
        }
        const auto* profile = impl.economy.pads.point(pad->second.state.type_id);
        const auto state = stage.pads.find(pad->first);
        const auto* builder = impl.player_of(issuer);
        const auto& source = pad->second.state;
        const auto* seller = impl.land ? impl.land->seller(source.type_id) : nullptr;
        const ConstructionProfile* child = nullptr;
        math::Fixed price;
        std::optional<math::Vec3> socket;
        // EX-60: the AI's pad execution and a script's Build start the construction at once and charge nothing here.
        const bool direct = player->ai || build->scripted;
        if (!builder || !impl.allied(source.owner, issuer) || impl.economy.disabled_types.contains(build->type)
            || (state != stage.pads.end() && (state->second.under_construction || state->second.constructed
                || tick < state->second.cooldown_until))) return finish(RejectReason::cannot_produce);
        if (seller) {
            // WBP-09/10: use the actual member again after combat and on delayed
            // delivery. No reservation, station queue, AI shortcut or second fog scan.
            if (profile || !builder->commandable() || direct || command.origin == CommandOrigin::engine
                || (impl.setup.controllers && source.control != UnitControl::mobile)
                || session_detail::controller_admission(impl.setup, command, source) != RejectReason::none)
                return finish(RejectReason::unit_not_controlled);
            const auto* offer = seller->find(builder->faction_id, build->type);
            socket = impl.land->build_site(source);
            const auto* abilities = impl.abilities.find(source.type_id);
            // A missing slot is past every list (an optional here trips gcc 14 -Wmaybe-uninitialized).
            constexpr auto no_slot = static_cast<std::size_t>(-1);
            const auto slot = abilities ? ability_slot(*abilities, AbilityKind::deploy).value_or(no_slot) : no_slot;
            if (!offer || !socket || !pad->second.abilities || slot >= pad->second.abilities->slots.size()
                || !pad->second.abilities->slots[slot].active || abilities->abilities[slot].expiration_frames
                || !pad->second.durability || stage.arrivals.contains(pad->first)
                || (state != stage.pads.end() && state->second.contents_locked))
                return finish(RejectReason::cannot_produce);
            child = &offer->product;
            price = child->price;
            auto total = staged.size();
            for (const auto& row : impl.land->garrison_entries) total += row.second.hidden.size();
            if (total >= max_units || stage.next_id >= script_creation_namespace
                || !child->type || !child->constructed || child->constructed == child->type || !child->seconds
                || price < math::Fixed{} || impl.economy.disabled_types.contains(child->constructed)
                || !impl.durability.find(child->type) || !impl.durability.find(child->constructed)
                || stage.next_id == invalid_entity_id) return finish(RejectReason::cannot_produce);
            BuildOption terms;
            terms.type = child->type;
            terms.available = true;
            terms.requirements = offer->requirements;
            if (!production_allowed(terms, true,
                [&](TypeId type) { return impl.production_counts(issuer, type, stage.ledgers); }))
                return finish(RejectReason::cannot_produce);
        } else {
            const auto* menu = impl.economy.menu(source.type_id, builder->faction_id);
            const auto* option = menu ? menu->find(build->type) : nullptr;
            child = impl.economy.pads.child(build->type);
            // WBP-48: the computer player's order names its structure itself and needs no entry in this pad's menu. An entry that is
            // there but cannot be bought refuses it as it does a human's order.
            if (!profile || !profile->build_pad || state == stage.pads.end() || !child || (option ? !option->available : !player->ai))
                return finish(RejectReason::cannot_produce);
            if (!executing_pad && impl.fog && !impl.fog->revealed(
                    static_cast<std::size_t>(builder - impl.setup.players.data()), source.position))
                return finish(RejectReason::cannot_produce);
            price = impl.setup.campaign && option ? option->price : child->price;
        }
        if (!direct && ledger->credits < price) return finish(RejectReason::insufficient_credits);
        if (!direct && !executing_pad) {
            // WBP-09: schedule the human event; WBP-10 rechecks after command delivery.
            stage.pad_requests.push_back(command);
            return finish(RejectReason::none);
        }
        // WBP-10: debit precedes creation and has no cancellation/refund transaction.
        if (!direct) ledger->credits = math::Fixed::from_raw(ledger->credits.raw() - price.raw());
        const auto* health = impl.durability.find(child->type);
        const auto seconds = !player->ai ? child->seconds
            : scaled_ai_seconds(child->seconds, player->ai_build_time_multiplier);
        if (health == nullptr || seconds == 0 || stage.next_id == invalid_entity_id) return finish(RejectReason::cannot_produce);
        if (!socket) {
            const auto transform = math::to_matrix(source.rotation, source.position);
            if (!transform) return Void::failure(transform.error());
            const auto position = math::transform_point(transform.value(), profile->attachment);
            if (!position) return Void::failure(position.error());
            socket = position.value();
        }
        const auto id = stage.next_id;
        const auto pad_id = pad->first; // UnitStage insertion can move the pad.
        UnitState child_state{id, child->type, issuer, *socket, source.rotation, {}};
        if (auto assigned = impl.attribute_output(child_state, command.issuing_seat); !assigned) return assigned;
        auto created = impl.new_unit(child_state, tick);
        created.durability->hull = initial_construction_hull;
        if (seller) {
            impl.adjust_owned(child_state, true);
            ++ledger->lifetime[child->type];
        }
        stage.pad_stage.touch(pad_id);
        auto& link = stage.pads.try_emplace(pad_id, PadState{source.owner}).first->second;
        staged.emplace(id, std::move(created));
        stage.construction_stage.touch(id);
        stage.construction.emplace(id, begin_construction(pad_id, issuer, tick, seconds, health->max_hull));
        link.under_construction = id;
        link.cooldown_until = 0;
        link.cooldown_start = 0;
        stage.next_id = id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : id + 1;
        const std::array<EntityId, 1> created_defaults{id};
        if (auto defaults = impl.request_creation_defaults(created_defaults, staged, stage, tick); !defaults) return defaults;
        if (!executing_pad) events.push_back(event);
        // EX-60: sequence 1 marks a script's start, which gives the owner no local build cue.
        events.push_back(Event{tick, EventKind::pad_construction_started, issuer, build->scripted ? 1U : 0U, id});
        return Void::success();
    }
    if (const auto* buy = std::get_if<BuyPayload>(&command.payload)) {
        const auto station = staged.find(command.units.front());
        if (station == staged.end()) return finish(RejectReason::unit_not_live);
        const auto* option = impl.build_option(station->second, issuer, buy->type);
        if (option == nullptr) return finish(RejectReason::cannot_produce);
        if (!production_allowed(*option, true,
            [&](const TypeId type) { return impl.production_counts(issuer, type, stage.ledgers); })) {
            return finish(RejectReason::cannot_produce);
        }
        if (impl.setup.domain == BattleDomain::land && !impl.setup.campaign && option->kind == BuildKind::upgrade
            && !land_research_allowed(impl, &staged, stage, station->first, issuer, *option))
            return finish(RejectReason::cannot_produce);
        const auto entry_id = ledger->next_queue_entry_id;
        const auto preferred = command.origin == CommandOrigin::seat ? command.issuing_seat
            : station->second.state.controller_seat;
        const auto caller = impl.output_controller(issuer, preferred, entry_id - 1);
        if (impl.setup.controllers && option->kind == BuildKind::unit
            && std::any_of(impl.setup.controllers->factions.begin(), impl.setup.controllers->factions.end(),
                [&](const auto& row) { return row.player == issuer; }) && caller.value == 0)
            return finish(RejectReason::cannot_produce);
        const auto result = queue_build(*ledger, *player, impl.economy, *option, station->first, tick, buy->prepaid);
        if (result == RejectReason::none && impl.setup.controllers) {
            QueueEntry* added = nullptr;
            for (auto& queue : ledger->queues) {
                const auto found = std::find_if(queue.begin(), queue.end(),
                    [&](const auto& row) { return row.entry_id == entry_id; });
                if (found != queue.end()) { added = &*found; break; }
            }
            if (added == nullptr) return Void::failure(detail::diagnostic(
                diagnostic_codes::worker_failure, "accepted build lost its queue identity"));
            added->controller_seat = caller;
        }
        if (result == RejectReason::none) stage.cues.push_back({issuer, buy->type, tick, BattleEconomyCue::Kind::started});
        return finish(result);
    }
    if (const auto* cancel = std::get_if<CancelPayload>(&command.payload)) {
        const auto& queue = ledger->queues[cancel->queue];
        const auto found = cancel->entry_id != 0
            ? std::find_if(queue.begin(), queue.end(), [&](const QueueEntry& entry) { return entry.entry_id == cancel->entry_id; })
            : (cancel->index < queue.size() ? queue.begin() + cancel->index : queue.end());
        const auto type = found != queue.end() ? found->type : TypeId{};
        const auto removed = cancel->entry_id != 0
            ? cancel_build_entry(*ledger, *player, static_cast<BuildQueue>(cancel->queue), cancel->entry_id, tick)
            : cancel_build(*ledger, *player, static_cast<BuildQueue>(cancel->queue), cancel->index, tick);
        if (!removed) return Void::failure(removed.error());
        if (removed.value()) stage.cues.push_back({issuer, type, tick, BattleEconomyCue::Kind::cancelled});
        return finish(removed.value() ? RejectReason::none : RejectReason::no_queue_entry);
    }
    return std::nullopt;
}

core::Result<void> execute_economy_reinforcement(auto& impl, const PlayerCommand& command, const std::uint64_t tick,
    auto& staged, auto& stage, PlayerEconomy* ledger, const std::optional<EconomyPlayer>& player, auto& finish,
    Event& event, const CollisionWorld* collisions) {
    using Void = core::Result<void>;
    const auto issuer = command.key.player_id;
    const auto& reinforce = std::get<ReinforcePayload>(command.payload);
    const CampaignReserve* campaign_reserve = nullptr;
    if (impl.economy.campaign) {
        if (!impl.setup.campaign || reinforce.pool_token == 0) return finish(RejectReason::not_in_pool);
        const auto& reserves = impl.setup.campaign->reserves;
        const auto found = std::lower_bound(reserves.begin(), reserves.end(), reinforce.pool_token,
            [](const auto& row, const auto id) { return row.id < id; });
        if (found == reserves.end() || found->id != reinforce.pool_token || found->owner != issuer
            || found->type != reinforce.type) return finish(RejectReason::not_in_pool);
        if (found->restricted) return finish(RejectReason::cannot_produce);
        const auto* hero = impl.economy.hero(reinforce.type);
        if (hero && !hero->riders.empty() && found->contained.empty()) return finish(RejectReason::cannot_produce);
        campaign_reserve = &*found;
    }
    if (impl.economy.disabled_types.contains(reinforce.type)) {
        return finish(RejectReason::cannot_produce);
    }
    if (impl.outcome) return finish(RejectReason::battle_decided); // WR-19, before creation/pool consumption
    // WST-43: a player the battle's story blocks reinforces nothing, human or AI.
    if (std::binary_search(impl.story_world.reinforcement_blocked.begin(), impl.story_world.reinforcement_blocked.end(), issuer))
        return finish(RejectReason::cannot_produce);
    auto pooled = ledger->pool.end();
    if (reinforce.pool_token == 0) {
        pooled = std::find(ledger->pool.begin(), ledger->pool.end(), reinforce.type);
    } else {
        const auto token = std::find(ledger->pool_tokens.begin(), ledger->pool_tokens.end(), reinforce.pool_token);
        if (token != ledger->pool_tokens.end()) {
            const auto index = static_cast<std::size_t>(token - ledger->pool_tokens.begin());
            if (index < ledger->pool.size() && ledger->pool[index] == reinforce.type)
                pooled = ledger->pool.begin() + static_cast<std::ptrdiff_t>(index);
        }
    }
    if (pooled == ledger->pool.end()) return finish(RejectReason::not_in_pool);
    const auto pool_index = static_cast<std::size_t>(pooled - ledger->pool.begin());
    const auto pool_token = pool_index < ledger->pool_tokens.size() ? ledger->pool_tokens[pool_index] : 0;
    std::int64_t owned = 0;
    for (const auto& [id, share] : stage.shares) {
        static_cast<void>(id);
        if (share.owner == issuer) owned += share.share;
    }
    const auto population = impl.population_of(campaign_reserve && campaign_reserve->purchase_type != 0
        ? campaign_reserve->purchase_type : reinforce.type);
    const auto count = population_count(owned, impl.economy.population_allow_fraction);
    if (count > player->population_cap || population > player->population_cap - count) {
        stage.cues.push_back({issuer, reinforce.type, tick, BattleEconomyCue::Kind::unit_cap});
        return finish(RejectReason::no_population_room);
    }
    // WR-25: tracking, including a layer rebuilt by an earlier command, starts at the staged frame.
    const DiagnosticTimer placement_timer;
    auto valid = impl.placement_valid(issuer, reinforce.type, reinforce.position, staged, tick + 1, collisions,
        stage.placement_work, nullptr, reinforce.facing_yaw);
    if (stage.placement_work != nullptr) {
        stage.placement_work->nanoseconds += placement_timer.elapsed_nanoseconds();
    }
    if (!valid) return Void::failure(valid.error());
    if (!valid.value()) return finish(RejectReason::invalid_position);
    const auto context = command_context(command.key) + ": ";
    const auto arrival_yaw = reinforce.facing_yaw.value_or(player->reinforcement_yaw);
    const auto direction = planar_direction(arrival_yaw);
    const auto rotation = yaw_rotation(arrival_yaw);
    if (!direction || !rotation) {
        return Void::failure(detail::diagnostic(diagnostic_codes::worker_failure, context + "reinforcement facing"));
    }
    const auto* hero = impl.economy.hero(reinforce.type);
    const auto deployed = hero != nullptr ? hero->deployed : reinforce.type;
    const auto preferred = command.origin == CommandOrigin::seat ? command.issuing_seat : SeatId{};
    UnitState attribution{0, deployed, issuer};
    if (auto assigned = impl.attribute_output(attribution, preferred, pool_token); !assigned)
        return finish(RejectReason::cannot_produce);
    // Admission and arrival policy stay with reinforcement; company creation only
    // applies these explicit choices to the staged births (PL-08, PU-34/35).
    attribution.position = {reinforce.position.x, reinforce.position.y, {}};
    attribution.rotation = rotation.value();
    typename std::remove_reference_t<decltype(impl)>::CompanySpawn request;
    request.prototype = attribution;
    request.yaw = arrival_yaw;
    request.placement = std::remove_reference_t<decltype(impl)>::CompanyPlacement::reinforcement;
    request.arrival = true;
    request.vulnerable = true;
    request.population = population;
    request.scan_delay = arrival_frames;
    request.persistent_root = campaign_reserve != nullptr ? campaign_reserve->id : invalid_entity_id;
    auto birth = impl.spawn_company(request, staged, stage, tick);
    if (!birth) return Void::failure(birth.error());
    event.unit = birth.value().root;
    if (campaign_reserve != nullptr && (campaign_reserve->purchase_type != 0 || !campaign_reserve->contained.empty())) {
        auto& carrier = staged.at(event.unit).state;
        impl.adjust_owned(carrier, false);
        carrier.purchase_type = campaign_reserve->purchase_type;
        carrier.contained = campaign_reserve->contained;
        impl.adjust_owned(carrier, true);
    } else if (hero != nullptr) {
        auto& carrier = staged.at(event.unit).state;
        impl.adjust_owned(carrier, false);
        carrier.purchase_type = reinforce.type;
        impl.adjust_owned(carrier, true);
        // WHE-49: created riders never enter independent spatial or combat phases.
        for (const auto& profile : hero->riders) {
            if (stage.next_id == invalid_entity_id)
                return Void::failure(detail::diagnostic(diagnostic_codes::resource_limit, context + "stable rider ID space exhausted"));
            CarriedObject rider;
            rider.entity_id = stage.next_id;
            rider.type_id = profile.type;
            rider.named_hero = profile.named;
            rider.generic_hero = profile.generic;
            if (!contain_object(carrier, rider, false))
                return Void::failure(detail::diagnostic(diagnostic_codes::worker_failure, context + "invalid rider parent"));
            stage.next_id = stage.next_id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : stage.next_id + 1;
        }
    }
    hold_contained_here(staged.at(event.unit).state);
    staged.at(event.unit).state.purchase_token = reinforce.pool_token;
    ledger->pool_controllers.erase(pool_token);
    if (pool_index < ledger->pool_tokens.size())
        ledger->pool_tokens.erase(ledger->pool_tokens.begin() + static_cast<std::ptrdiff_t>(pool_index));
    ledger->pool.erase(pooled);
    ++ledger->pool_version;
    return finish(RejectReason::none);
}

} // namespace

bool TacticalSession::build_allowed(const PlayerId player, const EntityId producer, const TypeId type,
    const std::span<const TypeId> pending_buys) const {
    const auto* option = build_option(player, producer, type);
    if (!option) return false;
    const auto pad = impl_->pads.find(producer);
    const bool research = impl_->setup.domain == BattleDomain::land && !impl_->setup.campaign
        && option->kind == BuildKind::upgrade && !impl_->economy.pads.child(type);
    if (pad != impl_->pads.end()) {
        if (impl_->setup.domain != BattleDomain::land || impl_->setup.campaign || impl_->economy.pads.child(type)) {
            return !pad->second.under_construction && !pad->second.constructed
                && impl_->completed_tick >= pad->second.cooldown_until;
        }
        const auto policy = impl_->economy.player_at(player, impl_->completed_tick);
        const auto* ledger = impl_->ledger_of(impl_->ledgers, player);
        if (!policy || !ledger || ledger->credits < option->price
            || (!policy->ai && ledger->queues[static_cast<std::size_t>(option->queue)].size() >= impl_->economy.max_queue))
            return false;
    }
    if (!production_allowed(*option, true, [&](const TypeId counted) { return production_counts(player, counted); }))
        return false;
    return !research || land_research_allowed(*impl_, nullptr, *impl_, producer, player, *option, pending_buys);
}

// #9996: only make the paid queue fronts and existing pad sites due. The normal services still
// check production rules, start the next timer, publish the finished child or add a unit to the pool.
void TacticalSession::Impl::complete_builds(const PlayerId player, const std::uint64_t tick,
    const std::function<LiveUnit*(EntityId)>& unit_of, std::vector<PlayerEconomy>& accounts) {
    if (auto* ledger = ledger_of(accounts, player)) {
        for (auto& queue : ledger->queues)
            if (!queue.empty() && queue.front().complete_frame > tick) queue.front().complete_frame = tick;
    }
    for (auto& [id, building] : construction_stage.values) {
        if (!building.parent || building.builder != player || building.finish_frame <= tick) continue;
        // The finished object inherits the unfinished one's hull fraction.
        auto* site = unit_of(id);
        if (site == nullptr || !site->durability) continue;
        const auto* profile = base_profile(site->state.owner, site->state.type_id);
        if (profile == nullptr) continue;
        construction_stage.touch(id);
        building.finish_frame = tick;
        site->durability->hull = profile->max_hull;
    }
}

std::vector<PlayerId> TacticalSession::Impl::console_switch_players(std::vector<PlayerId> on, const std::uint64_t tick) const {
    std::erase_if(on, [&](const PlayerId player) {
        if (setup.controllers) for (const auto& faction : setup.controllers->factions)
            if (faction.player == player) return faction.mode != FactionController::humans;
        const auto account = economy.player_at(player, tick);
        return account && account->ai;
    });
    return on;
}

core::Result<void> TacticalSession::Impl::execute_economy(const PlayerCommand& command, const std::uint64_t tick,
    UnitStage& staged, EconomyStage& stage, std::vector<Event>& events,
    const CollisionWorld* collisions, const bool executing_pad) {
        using Void = core::Result<void>;
        const auto issuer = command.key.player_id;
        Event event{
            .tick = tick,
            .kind = EventKind::order_accepted,
            .player = issuer,
            .sequence = command.key.sequence,
            .unit = command.units.empty() ? invalid_entity_id : command.units.front(),
            .order = order_kind(command.payload),
            .reason = RejectReason::none,
            .hardpoint = 0,
        };
        const auto finish = [&](const RejectReason reason) {
            event.reason = reason;
            if (reason != RejectReason::none) event.kind = EventKind::order_rejected;
            events.push_back(event);
            return Void::success();
        };
        auto* ledger = ledger_of(stage.ledgers, issuer);
        const auto player = economy.player_at(issuer, tick);
        if (const auto* created = std::get_if<ScriptCreateObjectPayload>(&command.payload)) {
            // SSU-03: the hosted factory currently admits ordinary space upgrade objects.
            // Queue completion's lifetime, tech and previous-level bookkeeping is not a factory action.
            // A staged wrapper has already been returned: execution failure aborts the whole tick.
            const auto* profile = economy.upgrade(created->type);
            auto* owner = ledger_of(stage.ledgers, created->owner);
            if (profile == nullptr) {
                // A data-defined unit, squadron or company: the same birth a reinforcement makes (nearest free spot), with
                // no purchase, queue or population transaction, so its owner needs no account of its own (a background
                // player's units are created like the map's own). Each object it makes carries the script reference
                // base + k (members in creation order, then the team containers), so same-tick and later script commands
                // reach it. A reference the world already holds, or more objects than a reference block, aborts the tick
                // as a staged wrapper has already been returned.
                // SSU-06: a hero company is created as its deployed space body with its heroes aboard, as a reinforcement
                // deploys it (WHE-49).
                const auto* hero = economy.hero(created->type);
                const TypeId body = hero != nullptr ? hero->deployed : created->type;
                const bool spawnable = motion.squadrons.find_squadron(body) != nullptr
                    || motion.squadrons.find_craft(body) != nullptr || economy.footprint_of(body) != nullptr;
                // A campaign battle keeps no tactical credit ledger (its reinforcements are the campaign's), so a debug creation needs the
                // owner to be a player of the battle, not a ledger; the factory path takes no purchase, queue or population transaction.
                // A script's creation needs its issuer to be a player of the battle, with or without an account (SSU-08: it goes out
                // in the name its same-step orders use, so they run after it). DC-6: a typed console line must not end the battle; a
                // debug creation that cannot be made is a rejection.
                const auto battle_player = [&](const PlayerId id) {
                    return std::any_of(setup.players.begin(), setup.players.end(), [&](const auto& row) { return row.player_id == id; });
                };
                const bool owner_admitted = command.debug ? battle_player(created->owner) : battle_player(issuer);
                if (!owner_admitted || setup.domain != BattleDomain::space || !spawnable
                    || economy.disabled_types.contains(created->type)) {
                    if (command.debug) return finish(RejectReason::cannot_produce);
                    return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                        "script object factory cannot create the requested type for this player"));
                }
                for (const auto& [id, unit] : staged)
                    if (unit.script_view && unit.script_view->identity >= created->identity
                        && unit.script_view->identity < created->identity + script_reference_member_limit) {
                        if (command.debug) return finish(RejectReason::cannot_produce);
                        return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                            "script object factory creation reference is already retained"));
                    }
                if (command.debug) {
                    // DC-6: the checks the script host makes before it stages a creation, so a typed line is refused up front
                    // (a spawn that fails half way would leave the staged units changed, which only an abort can undo).
                    const auto layout = motion.squadrons.spawn_layout(created->type);
                    if (!layout || layout->members == 0 || layout->members > script_reference_member_limit
                        || layout->teams.size() > script_reference_member_limit - layout->members
                        || stage.next_id == invalid_entity_id)
                        return finish(RejectReason::cannot_produce);
                }
                // TL-20: a Reinforce_Unit only enters the battle's waiting creations here, as the debug build's call only makes its
                // block; each poll of the block then tries once.
                const bool polled = script_creation_polled(created->reinforcement) && !command.debug && stage.pending_creations != nullptr;
                std::size_t waiting_at = 0;
                if (polled) {
                    auto& waiting = *stage.pending_creations;
                    const auto held = std::find_if(waiting.begin(), waiting.end(),
                        [&](const PendingCreation& entry) { return entry.payload.identity == created->identity; });
                    if (stage.polled_creation != created->identity) {
                        if (held != waiting.end())
                            return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                                "script object factory creation reference is already waiting"));
                        waiting.push_back(PendingCreation{issuer, command.key.sequence, *created, 0, std::nullopt});
                        return finish(RejectReason::none);
                    }
                    if (held == waiting.end())
                        return Void::failure(detail::diagnostic(diagnostic_codes::worker_failure, "the polled script creation is not waiting"));
                    waiting_at = static_cast<std::size_t>(held - waiting.begin());
                }
                CompanySpawn request;
                request.prototype = UnitState{0, body, created->owner};
                request.prototype.position = created->position;
                request.prototype.rotation = math::identity_quat();
                // SSU-06: a Spawn_Unit creation faces the map origin (the planar direction from its position to (0, 0); a
                // creation on the origin keeps the zero heading, FM-27). A Reinforce_Unit creation faces its owner's reinforcement
                // facing (TL-20). Every other creation keeps the zero facing.
                if ((created->reinforcement & script_creation_faces_origin) != 0) {
                    const auto toward = math::atan2_turn(math::Fixed::from_raw(-created->position.y.raw()),
                        math::Fixed::from_raw(-created->position.x.raw()));
                    math::Fixed degrees{};
                    if (!toward || !math::try_multiply(toward.value(), math::Fixed::from_raw(360 * math::Fixed::scale), degrees))
                        return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                            "script creation facing is out of range"));
                    auto facing = yaw_rotation(degrees);
                    if (!facing) return Void::failure(facing.error());
                    request.prototype.rotation = facing.value();
                    request.yaw = degrees; // a squadron's craft launch on the same heading
                    // SSU-13: each object it makes takes the open-position search from the facing less 45 degrees; a hero
                    // company's transport is created on the point.
                    math::Fixed start{};
                    if (!math::try_add(degrees, math::Fixed::from_raw(start_search_angle_offset_degrees * math::Fixed::scale), start))
                        return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                            "script creation search bearing is out of range"));
                    if (hero == nullptr) request.open_search_start = start;
                } else if (script_creation_polled(created->reinforcement)) {
                    // TL-20/PU-34: the debug build brings a space Reinforce_Unit in through its space reinforcement, which
                    // creates the unit with its owner's arrival facing; a side without an economy account has the zero facing.
                    const auto* account = economy.player(created->owner);
                    const auto degrees = account != nullptr ? account->reinforcement_yaw : math::Fixed{};
                    auto facing = yaw_rotation(degrees);
                    if (!facing) return Void::failure(facing.error());
                    request.prototype.rotation = facing.value();
                    request.yaw = degrees; // a squadron's craft launch on the same heading
                    // TL-20: that space reinforcement brings the unit in through the hyperspace arrival of a reinforcement
                    // (PU-35..39) with its elevated vulnerability (PU-38); its block finishes at the arrival's end.
                    if (!command.debug) {
                        request.arrival = true;
                        request.vulnerable = true;
                        request.scan_delay = arrival_frames;
                    }
                }
                // #9969: a console creation in a controllers battle belongs to the typing seat (else to a seat of its owner's faction), so
                // the player can select and order it.
                if (command.debug) {
                    if (auto assigned = attribute_output(request.prototype,
                            command.origin == CommandOrigin::seat ? command.issuing_seat : SeatId{}); !assigned)
                        return finish(RejectReason::cannot_produce);
                } else {
                    // WGS-P11 (legacy #10527): so does a script's creation: the seat of the object whose script made it, when
                    // that seat plays the new units' side, else a seat of that side. A side with no eligible seat keeps
                    // the creation uncontrolled. A polled creation lists poll references, not a source.
                    SeatId preferred{};
                    if (!polled && command.units.size() == 1) {
                        const auto source = staged.find(command.units.front());
                        if (source != staged.end() && source->second.state.owner == created->owner)
                            preferred = source->second.state.controller_seat;
                    }
                    if (!attribute_output(request.prototype, preferred, stage.next_id)) {
                        request.prototype.control = UnitControl::none;
                        request.prototype.controller_seat = {};
                    }
                }
                request.placement = CompanyPlacement::reinforcement;
                // TL-20 / SSU-06: a Reinforce_Unit creation takes population shares, as a reinforcement does; a Spawn_Unit
                // creation takes them only for a squadron's craft, a single ship none.
                if ((created->reinforcement & script_creation_population) != 0
                    && ((created->reinforcement & script_creation_faces_origin) == 0 || motion.squadrons.find_squadron(created->type) != nullptr))
                    request.population = population_of(created->type);
                // TL-20: a Reinforce_Unit that obeys the reinforcement rules arrives only where its owner may bring a unit in,
                // as the debug build's reinforcement block steps it: a step waits while the owner has no room under its unit
                // cap (its faction's Space_Tactical_Unit_Cap, its account's when it has one, against its population),
                // else tests the requested point, then one ring further out each step (the first at 1000 inside a non-allied
                // prevention circle), and the unit arrives at the first point the placement verdict accepts. Each poll of its
                // block is one step. Once the rings lie wholly outside the playable bounds (every candidate then clamps onto
                // the edge) the unit arrives at the requested point.
                std::optional<bool> held_exclusion;
                if ((created->reinforcement & script_creation_obey_rules) != 0 && !command.debug) {
                    std::uint32_t last_ring = 0;
                    if (economy.bounds) {
                        const auto span = [](const math::Fixed low, const math::Fixed high, const math::Fixed at) {
                            return std::max(std::abs(at.raw() - low.raw()), std::abs(high.raw() - at.raw())) / math::Fixed::scale;
                        };
                        const auto wide = span((*economy.bounds)[0], (*economy.bounds)[2], created->position.x);
                        const auto tall = span((*economy.bounds)[1], (*economy.bounds)[3], created->position.y);
                        last_ring = static_cast<std::uint32_t>(std::min<std::int64_t>((wide + tall) / 500 + 2, 4096));
                    }
                    std::uint32_t attempt = polled ? (*stage.pending_creations)[waiting_at].attempt : 0U;
                    // A side without an account waits on its faction's Space_Tactical_Unit_Cap (none: it does not wait).
                    std::optional<std::uint32_t> unit_cap;
                    if (const auto* account = economy.player(created->owner); account != nullptr) unit_cap = account->population_cap;
                    else if (const auto row = std::find_if(setup.players.begin(), setup.players.end(),
                                 [&](const auto& player) { return player.player_id == created->owner; }); row != setup.players.end()) {
                        const auto cap = std::lower_bound(economy.faction_space_caps.begin(), economy.faction_space_caps.end(),
                            row->faction_id, [](const auto& entry, const FactionId id) { return entry.first < id; });
                        if (cap != economy.faction_space_caps.end() && cap->first == row->faction_id) unit_cap = cap->second;
                    }
                    bool room = true;
                    if (unit_cap) {
                        std::int64_t owned = 0;
                        for (const auto& [id, share] : stage.shares) {
                            static_cast<void>(id);
                            if (share.owner == created->owner) owned += share.share;
                        }
                        const auto count = population_count(owned, economy.population_allow_fraction);
                        const auto population = population_of(created->type);
                        room = count <= *unit_cap && population <= *unit_cap - count;
                    }
                    // Without a staged list (a creation outside the frame's commands) the search runs to its end at once.
                    std::optional<math::Vec3> point;
                    bool exhausted = !polled;
                    if (room || !polled) {
                        auto found = obey_rules_point(created->owner, body, created->position, staged, tick, attempt,
                            polled ? 1U : last_ring + 1U);
                        if (!found) return Void::failure(found.error());
                        point = found.value();
                        exhausted = exhausted || (attempt == 0 ? 0U : 1U + (attempt - 1U) / 10U) > last_ring;
                    }
                    if (!point && !exhausted) {
                        (*stage.pending_creations)[waiting_at].attempt = attempt;
                        return finish(RejectReason::none);
                    }
                    if (point) {
                        request.prototype.position.x = point->x;
                        request.prototype.position.y = point->y;
                    }
                }
                if (polled) {
                    auto& waiting = *stage.pending_creations;
                    held_exclusion = waiting[waiting_at].ai_excluded;
                    waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(waiting_at));
                }
                // SSU-07: a special weapon (Spawn_Special_Weapon) stands at its source, raised only by its own height (LZ-01),
                // not on its flight layer: M09's Hypervelocity Gun stands inside Carida, as the original's shot shows.
                if (const auto* weapon_profile = combat.find(body); weapon_profile != nullptr && weapon_profile->planetary_weapon) {
                    request.placement = CompanyPlacement::exact;
                    if (const auto* footprint = economy.footprint_of(body); footprint != nullptr
                        && !math::try_add(request.prototype.position.z, footprint->layer_z, request.prototype.position.z))
                        return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                            "script special weapon height is out of range"));
                }
                auto birth = spawn_company(request, staged, stage, tick);
                if (!birth) return Void::failure(birth.error());
                const auto& made = birth.value();
                if (hero != nullptr) {
                    auto& carrier = staged.at(made.root).state;
                    adjust_owned(carrier, false);
                    carrier.purchase_type = created->type;
                    adjust_owned(carrier, true);
                    for (const auto& rider_profile : hero->riders) {
                        if (stage.next_id == invalid_entity_id)
                            return Void::failure(detail::diagnostic(diagnostic_codes::resource_limit, "stable rider ID space exhausted"));
                        CarriedObject rider;
                        rider.entity_id = stage.next_id;
                        rider.type_id = rider_profile.type;
                        rider.named_hero = rider_profile.named;
                        rider.generic_hero = rider_profile.generic;
                        if (!contain_object(carrier, rider, false))
                            return Void::failure(detail::diagnostic(diagnostic_codes::worker_failure, "invalid rider parent"));
                        stage.next_id = stage.next_id == std::numeric_limits<EntityId>::max() ? invalid_entity_id : stage.next_id + 1;
                    }
                    hold_contained_here(carrier);
                }
                if (made.members.size() + made.teams.size() > script_reference_member_limit)
                    return Void::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                        "script object factory creation exceeds its reference block"));
                // T-10: a ship that Spawn_Unit or Create_Generic_Object makes has no movement formation until its first
                // order; a Reinforce_Unit's arrives with one.
                if (!polled && !command.debug)
                    for (const auto id : made.members) {
                        auto& unit = staged.at(id);
                        if (unit.combat && motion.find(unit.state.type_id) != nullptr && !motion.squadrons.find_craft(unit.state.type_id))
                            unit.combat->formationless = true;
                    }
                std::uint64_t reference = created->identity;
                for (const auto& group : {&made.members, &made.teams}) for (const auto id : *group) {
                    auto& view = staged.at(id).script_view.emplace();
                    view.identity = reference++;
                    // TL-20: a Prevent_AI_Usage aimed at the creation while it waited.
                    if (held_exclusion) view.ai_excluded = *held_exclusion;
                }
                event.unit = made.root;
                return finish(RejectReason::none);
            }
            if (ledger == nullptr || !player || setup.domain != BattleDomain::space || owner == nullptr
                || profile == nullptr || !profile->script_creatable()
                || economy.disabled_types.contains(created->type)) {
                if (command.debug) return finish(RejectReason::cannot_produce);
                return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                    "script object factory cannot create the requested type for this player"));
            }
            if (stage.next_id == invalid_entity_id || (stage.next_id & script_creation_namespace) != 0) {
                if (command.debug) return finish(RejectReason::cannot_produce);
                return Void::failure(detail::diagnostic(diagnostic_codes::resource_limit,
                    "script object factory physical identity space exhausted"));
            }
            for (const auto& account : stage.ledgers) for (const auto& held : account.completed)
                if (held.script_identity == created->identity) {
                    if (command.debug) return finish(RejectReason::cannot_produce);
                    return Void::failure(detail::diagnostic(diagnostic_codes::invalid_command,
                        "script object factory creation reference is already retained"));
                }
            CompletedBuild held;
            held.type = created->type;
            held.object = stage.next_id++;
            held.script_identity = created->identity;
            held.script_position = created->position;
            owner->completed.push_back(std::move(held));
            event.unit = created->identity;
            return finish(RejectReason::none);
        }
        if (const auto* cheat = std::get_if<BattleCheatPayload>(&command.payload)) {
            if (cheat->kind == BattleCheatKind::complete) {
                complete_builds(static_cast<PlayerId>(cheat->value), tick, [&staged](const EntityId id) -> LiveUnit* {
                    const auto found = staged.find(id);
                    return found == staged.end() ? nullptr : &found->second;
                }, stage.ledgers);
                return finish(RejectReason::none);
            }
            if (cheat->kind != BattleCheatKind::grant_credits) return finish(RejectReason::cannot_produce);
            // The console's credit grant (BattleCheatKind::grant_credits): the NAMED player's ledger changes, whoever typed it,
            // so any slot can be credited or debited from the typist's own key. The amount is exact: an AI's income multiplier
            // (WPR-12, a rule for earned credits) does not scale a grant. A balance never goes below zero (change_credits).
            auto target_player = economy.player_at(static_cast<PlayerId>(cheat->value), tick);
            auto* target_ledger = ledger_of(stage.ledgers, static_cast<PlayerId>(cheat->value));
            if (target_ledger == nullptr || !target_player) return finish(RejectReason::no_economy);
            target_player->credit_multiplier = math::Fixed::from_raw(math::Fixed::scale);
            const auto balance = change_credits(*target_ledger, *target_player, math::Fixed::from_raw(static_cast<std::int64_t>(cheat->type)));
            if (!balance) return Void::failure(balance.error());
            return finish(RejectReason::none);
        }
        if (ledger == nullptr || !player) return finish(RejectReason::no_economy);
        if (auto handled = execute_economy_transfers(*this, command, tick, staged, stage, events, ledger, player, finish); handled)
            return std::move(*handled);
        if (auto handled = execute_economy_production(*this, command, tick, staged, stage, events, event, ledger, player, finish, executing_pad); handled)
            return std::move(*handled);
        // LC-42..51: land reinforcement admits a whole company against the land cap and lands it after a delay.
        if (setup.domain == BattleDomain::land) return execute_land_reinforcement(command, tick, staged, stage, *ledger, *player, event, events);
        return execute_economy_reinforcement(*this, command, tick, staged, stage, ledger, player, finish, event, collisions);
    }

// WBP-25/44..46: admitted modifier objects discover and modify live income streams.
void TacticalSession::Impl::retire_income_modifier(PlayerEconomy& account, const CompletedBuild& held) const {
    const auto* profile = economy.upgrade(held.type);
    if (profile == nullptr || std::none_of(profile->income_modifiers.begin(), profile->income_modifiers.end(),
        [](const IncomeModifier& modifier) { return modifier.reverse; })) return;
    auto residual = held;
    residual.income_modifiers.clear();
    residual.income_modifiers.resize(profile->income_modifiers.size());
    account.income_residuals.push_back(std::move(residual));
}

core::Result<void> TacticalSession::Impl::service_income_modifiers(std::vector<PlayerEconomy>& accounts,
    const std::span<const LiveUnit> live, const std::span<const std::pair<EntityId, PlayerId>> streams,
    const std::uint64_t frame, const PartitionExecutor& executor, const NamedAbilityLocks& locks, const bool initialization_only) {
    using Void = core::Result<void>;
    auto& references = income_service_refs;
    references.clear();
    const auto append = [&](PlayerEconomy& account, CompletedBuild& held, const bool residual) {
        const auto* profile = economy.upgrade(held.type);
        if (profile == nullptr || profile->income_modifiers.empty()) return;
        held.income_modifiers.resize(profile->income_modifiers.size());
        for (std::size_t slot = 0; slot < profile->income_modifiers.size(); ++slot) {
            const auto& modifier = profile->income_modifiers[slot];
            auto& state = held.income_modifiers[slot];
            if (!modifier.automatic || !named_ability_enabled(locks, account.player, held.type,
                modifier.name, modifier.initially_enabled)) {
                state.attached.clear();
                state.initialized = false;
                continue;
            }
            if (residual && !modifier.reverse) continue;
            const bool due = !state.initialized || (!residual && !modifier.reverse && frame >= state.next_scan_frame);
            // Capacity planning is outside the worker phase; a repeated warmed scan adds no allocation.
            if (due) state.attached.reserve(streams.size());
            references.push_back({account.player, held.object, slot, &modifier, &state, residual});
        }
    };
    // This is the small admitted upgrade-object list, never a world-entity traversal.
    for (auto& account : accounts) {
        for (auto& held : account.completed) append(account, held, false);
        for (auto& held : account.income_residuals) append(account, held, true);
    }
    if (references.empty()) return Void::success();
    std::array<std::optional<core::Diagnostic>, tick_partition_count> errors{};
    const auto source = [&](const EntityId id) -> const LiveUnit* {
        const auto found = std::lower_bound(live.begin(), live.end(), id,
            [](const LiveUnit& unit, const EntityId key) { return unit.state.entity_id < key; });
        return found != live.end() && found->state.entity_id == id ? &*found : nullptr;
    };
    const auto serviced = executor.execute_phase("income-modifiers", tick_partition_count,
        [&](const std::size_t partition) {
            const auto range = partition_range(partition, references.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& reference = references[index];
                auto& state = *reference.state;
                const auto& modifier = *reference.profile;
                if (initialization_only && state.initialized) continue;
                const auto eligible = [&](const LiveUnit& unit) {
                    return unit.state.type_id == modifier.target_source
                        && (modifier.all_allies ? allied(reference.owner, unit.state.owner)
                                                : reference.owner == unit.state.owner);
                };
                std::erase_if(state.attached, [&](const EntityId id) {
                    const auto* current = source(id);
                    if (!current || economy.stream(current->state.type_id) == nullptr) return true;
                    // FD-42, WBP-25/26: an occupied stock mine locks its pad.
                    // If ownership does change, drop stale land contributions
                    // before payment. New attachments still wait for discovery.
                    return setup.domain == BattleDomain::land && !setup.campaign && !eligible(*current);
                });
                const bool initial = !state.initialized;
                const bool due = initial || (!reference.residual && !modifier.reverse && frame >= state.next_scan_frame);
                if (!due) continue;
                const bool apply = reference.residual ? modifier.reverse : !modifier.reverse;
                if (apply) {
                    for (const auto& [id, owner] : streams) {
                        static_cast<void>(owner); // eligibility reads live ownership, not cached placement identity
                        const auto* current = source(id);
                        if (!current || !eligible(*current)) continue;
                        const auto found = std::lower_bound(state.attached.begin(), state.attached.end(), id);
                        if (found == state.attached.end() || *found != id) state.attached.insert(found, id);
                    }
                } else {
                    // WBP-45: reverse activation removes this source's contributions and has no timer.
                    state.attached.clear();
                }
                state.initialized = true;
                if (reference.residual || modifier.reverse) {
                    state.next_scan_frame = 0;
                } else {
                    if (frame > std::numeric_limits<std::uint64_t>::max() - 150) {
                        errors[partition] = detail::diagnostic(diagnostic_codes::resource_limit,
                            "income modifier deadline exceeds the frame range");
                        break;
                    }
                    // WBP-45: randomized first phase, then 150 frames from actual service.
                    std::uint32_t offset = 150;
                    if (initial) {
                        CombatRandom random(setup.seed, frame, reference.object, 0xfffe0005U);
                        for (std::size_t draw = 0; draw <= reference.slot; ++draw) offset = random.uniform(0, 150);
                    }
                    state.next_scan_frame = frame + offset;
                }
            }
        });
    if (!serviced) return serviced;
    for (const auto& error : errors) if (error) return Void::failure(*error);
    return Void::success();
}

void TacticalSession::Impl::reduce_income(const std::vector<PlayerEconomy>& accounts, const EntityId stream,
    const std::span<IncomeCategory> categories) const {
    for (auto& category : categories) category.winners = {};
    const auto reduce = [&](const CompletedBuild& held, const bool residual) {
        const auto* profile = economy.upgrade(held.type);
        if (profile == nullptr) return;
        for (std::size_t slot = 0; slot < profile->income_modifiers.size() && slot < held.income_modifiers.size(); ++slot) {
            const auto& modifier = profile->income_modifiers[slot];
            if (modifier.reverse != residual) continue;
            const auto& state = held.income_modifiers[slot];
            if (std::binary_search(state.attached.begin(), state.attached.end(), stream)) {
                reduce_income_modifier(modifier, categories);
            }
        }
    };
    for (const auto& account : accounts) {
        for (const auto& held : account.completed) reduce(held, false);
        for (const auto& held : account.income_residuals) reduce(held, true);
    }
}

} // namespace eawr::sim::tactical
