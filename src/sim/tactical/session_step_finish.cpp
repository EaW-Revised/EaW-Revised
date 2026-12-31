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

void session_detail::Tick::set_special_hardpoint_gate(const PlayerId owner, const bool enabled) {
    // WSW-48: one sparse lifecycle notification writes each allied player's flag.
    // The latest notification wins; there is no reduction over other stations.
    for (const auto& player : impl_->setup.players) if (impl_->allied(owner, player.player_id)) {
        if (enabled) special_disabled_by_hardpoint_.erase(player.player_id);
        else special_disabled_by_hardpoint_.insert(player.player_id);
    }
}

void session_detail::Tick::set_named_hardpoint_gate(const UnitState& unit, const std::string_view name,
    const bool enabled) {
    if (const auto* profile = impl_->abilities.find(unit.type_id))
        radar_dirty_ = set_named_ability_lock(named_ability_locks_, unit.owner, *profile, name, !enabled)
            || radar_dirty_;
}

void session_detail::Tick::publish_special_hardpoints(const LiveUnit& unit) {
    const auto* profile = impl_->health_profile(unit);
    if (!profile || !unit.durability) return;
    for (std::size_t slot = 0; slot < profile->hardpoints.size(); ++slot) {
        if (!profile->hardpoints[slot].special_ability_name.empty())
            set_named_hardpoint_gate(unit.state, profile->hardpoints[slot].special_ability_name,
                !hardpoint_destroyed(*profile, *unit.durability, slot) && !hardpoint_disabled(*unit.durability, slot));
        if (profile->hardpoints[slot].allows_special_weapon_use)
            set_special_hardpoint_gate(unit.state.owner,
                !hardpoint_destroyed(*profile, *unit.durability, slot) && !hardpoint_disabled(*unit.durability, slot));
    }
}

bool session_detail::Tick::heal_fully(LiveUnit& unit) {
    const auto* profile = unit.durability && unit.durability->hull.raw() > 0 ? impl_->health_profile(unit) : nullptr;
    if (profile == nullptr) return false;
    // As at the end of a paid repair, only a hardpoint that works again writes its gates (WSW-48, WHD-05).
    for (const auto slot : restore_full_health(*profile, *unit.durability)) {
        const auto& point = profile->hardpoints[slot];
        if (point.allows_special_weapon_use) set_special_hardpoint_gate(unit.state.owner, true);
        if (!point.special_ability_name.empty()) set_named_hardpoint_gate(unit.state, point.special_ability_name, true);
    }
    return true;
}

void session_detail::Tick::sync_radar_creations(const UnitStage& staged, const EntityId first, const EntityId next) {
    // FC-75: visit only IDs allocated by this creation event, without writing other lifecycle gates.
    if (first == invalid_entity_id || first == next) return;
    for (auto id = first; id != next; ++id) {
        const auto added = staged.find(id);
        if (added != staged.end()) {
            auto slots = impl_->radar_slots(added->second.state.type_id);
            if (!slots.empty()) {
                if (!radar_roster_) radar_roster_ = impl_->radar_roster;
                impl_->record_radar_applied(named_ability_locks_, added->second.state.owner, added->second.state.type_id);
                radar_roster_->insert_or_assign(id, std::move(slots));
                radar_dirty_ = true;
            }
        }
        if (id == std::numeric_limits<EntityId>::max()) break;
    }
}

bool session_detail::domination_control(const VictoryRules& rules, const std::span<const SnapshotPlayer> players,
    const std::span<const StarbaseEntry> points, const PlayerId player, const EntityId switching, const CombatTable* content) {
    if (points.empty() || !std::binary_search(rules.contenders.begin(), rules.contenders.end(), player)) return false;
    const auto recipient = std::lower_bound(players.begin(), players.end(), player,
        [](const SnapshotPlayer& row, PlayerId id) { return row.player_id < id; });
    if (recipient == players.end() || recipient->player_id != player || recipient->neutral) return false;
    // LC-71: ignore the switching instance's old owner only during the handoff.
    return std::all_of(points.begin(), points.end(), [&](const StarbaseEntry& point) {
        return point.unit == switching || players_allied(players, player, point.owner, content);
    });
}

void session_detail::domination_transfer(std::optional<LandDominationHold>& hold, const VictoryRules& rules,
    const std::span<const SnapshotPlayer> players, const std::span<const StarbaseEntry> points,
    const StarbaseEntry transfer, const std::optional<std::int64_t> services, const CombatTable* content) {
    // Empty installed_players means the legacy contender list. Installation for this recipient matters only at expiry.
    if (!services || (rules.installed_players.empty() && rules.contenders.empty())) return;
    if (domination_control(rules, players, points, transfer.owner, transfer.unit, content))
        hold = LandDominationHold{transfer.owner, *services};
    else hold.reset();
}

void session_detail::Tick::note_lost_structure(const UnitState& lost) {
    const auto& types = impl_->economy.ground_structures;
    if (impl_->land && std::binary_search(types.begin(), types.end(), lost.type_id)) lost_structure_owners_.push_back(lost.owner);
}

bool session_detail::Tick::stands_as_ground_structure(const LiveUnit& unit) const {
    const auto& types = impl_->economy.ground_structures;
    // What has no hull left only waits for its removal. A death copy is drawn by the view and is no object of the battle.
    return std::binary_search(types.begin(), types.end(), unit.state.type_id)
        && (!unit.durability || unit.durability->hull.raw() > 0);
}

void session_detail::Tick::mark_beaten(const std::vector<PlayerId>& standing) {
    // The killed structure is itself still in the battle's list while its loss is judged, so the list is never empty here: the
    // loss of the very last structure of the battle counts like any other.
    for (const auto owner : lost_structure_owners_) {
        if (std::any_of(standing.begin(), standing.end(), [&](const PlayerId other) { return impl_->allied(owner, other); })) continue;
        for (const auto& account : impl_->ledgers)
            if (impl_->allied(owner, account.player)) impl_->beaten_players.insert(account.player);
    }
    lost_structure_owners_.clear();
}

void session_detail::Tick::judge_lost_structures(const std::vector<LiveUnit>& live) {
    if (lost_structure_owners_.empty()) return;
    std::vector<PlayerId> standing;
    for (const auto& unit : live) if (stands_as_ground_structure(unit)) standing.push_back(unit.state.owner);
    mark_beaten(standing);
}

void session_detail::Tick::track_victory_change(const UnitState* before, const UnitState* after, const bool evaluate) {
    if (!before && after) born_entity_ids_.push_back(after->entity_id);
    const auto& roster = radar_roster_ ? *radar_roster_ : impl_->radar_roster;
    auto slots = after ? impl_->radar_slots(after->type_id) : std::vector<std::size_t>{};
    if ((before && roster.contains(before->entity_id)) || !slots.empty()) {
        if (!radar_roster_) radar_roster_ = impl_->radar_roster;
        if (before) radar_roster_->erase(before->entity_id);
        if (after && !slots.empty()) {
            impl_->record_radar_applied(named_ability_locks_, after->owner, after->type_id);
            radar_roster_->insert_or_assign(after->entity_id, std::move(slots));
        }
        radar_dirty_ = true;
    }
    if (!before && after) if (const auto* health = impl_->durability.find(after->type_id))
        for (const auto& point : health->hardpoints)
            if (!point.special_ability_name.empty()) set_named_hardpoint_gate(*after, point.special_ability_name, true);
    // WSW-48: existing sparse creation notification; no additional entity scan.
    if (!before && after) if (const auto* health = impl_->durability.find(after->type_id))
        for (const auto& hardpoint : health->hardpoints) if (hardpoint.allows_special_weapon_use)
            set_special_hardpoint_gate(after->owner, true);
    // WPJ-17: sparse ordered creation notifications register static sources even
    // when victory is disabled, before a later same-frame jammer activation.
    if (!before && after) {
        const auto* combat = impl_->combat.find(after->type_id);
        const auto* ability = impl_->abilities.find(after->type_id);
        if (combat && (combat->passive_missile_shield_radius.raw() > 0
            || (ability && ability_slot(*ability, AbilityKind::missile_shield)))) {
            if (std::find(created_static_defences_.begin(), created_static_defences_.end(), after->entity_id) == created_static_defences_.end())
                created_static_defences_.push_back(after->entity_id);
            if (!projectile_defence_order_.empty()
                && std::find(projectile_defence_order_.begin(), projectile_defence_order_.end(), after->entity_id) == projectile_defence_order_.end())
                projectile_defence_order_.push_back(after->entity_id);
        }
    }
    const auto& rules = impl_->victory;
    if (rules.condition == VictoryCondition::none) return;
    const bool domination = rules.condition == VictoryCondition::control_point_domination;
    if (domination && !impl_->land) return;
    // WGT-29/WGM-51: campaign installs these alongside all-enemy-units, without a lobby choice.
    if (!pending_outcome_ && evaluate && before && !after && impl_->setup.campaign) {
        const auto leader = [&](auto&& self, const CarriedObject& object) -> bool {
            if (std::binary_search(rules.campaign_leaders.begin(), rules.campaign_leaders.end(), object.entity_id)) return true;
            return std::any_of(object.members.begin(), object.members.end(), [&](const auto& member) { return self(self, member); });
        };
        const bool lost_leader = std::binary_search(rules.campaign_leaders.begin(), rules.campaign_leaders.end(), before->entity_id)
            || std::any_of(before->contained.begin(), before->contained.end(), [&](const auto& object) { return leader(leader, object); });
        if (lost_leader || before->entity_id == rules.campaign_station) {
            const auto kind = lost_leader ? TswDeferredKind::leader : TswDeferredKind::station;
            // TSW-09, WGS-18: while a super weapon sequence or the story holds the victory tests, record this one for the release.
            if (!hold_victory_test(TswDeferredVictory{kind, before->owner, before->entity_id}))
                victory_leader_test(before->owner, before->entity_id, kind);
        }
    }
    const auto& types = rules.condition == VictoryCondition::all_enemy_units_destroyed ? rules.relevant_types : rules.starbase_types;
    const auto relevant = [&](const UnitState* unit) {
        return unit != nullptr && std::binary_search(types.begin(), types.end(), unit->type_id);
    };
    if (!relevant(before) && !relevant(after)) return;
    if (before != nullptr && after == nullptr && !victory_removed_.insert(before->entity_id).second) return;
    // VT-02, WCC-40: publish pending victory in the ordered destruction hook,
    // before any later damage delivery. Only relevant lifecycle hooks visit player/base rows.
    const bool all_units = rules.condition == VictoryCondition::all_enemy_units_destroyed;
    if (impl_->land) {
        const auto known = [&](const UnitState* unit) {
            return !unit || std::any_of(impl_->setup.players.begin(), impl_->setup.players.end(),
                [&](const Player& player) { return player.player_id == unit->owner; });
        };
        if (!known(before) || !known(after)) return;
    }
    const auto count_of = [&](const PlayerId owner) -> std::uint64_t& {
        const auto player = std::lower_bound(impl_->setup.players.begin(), impl_->setup.players.end(), owner,
            [](const Player& entry, const PlayerId value) { return entry.player_id < value; });
        return victory_counts_[static_cast<std::size_t>(player - impl_->setup.players.begin())];
    };
    bool lost_base = false;
    if (relevant(before)) {
        if (all_units) {
            auto& count = count_of(before->owner);
            if (count == 0) {
                if (impl_->land) return;
                victory_error_ = detail::diagnostic(diagnostic_codes::worker_failure,
                    "victory relevance count underflow for unit " + std::to_string(before->entity_id));
                return;
            }
            --count;
        } else {
            const auto base = std::find_if(pending_starbases_.begin(), pending_starbases_.end(),
                [&](const StarbaseEntry& entry) { return entry.unit == before->entity_id; });
            lost_base = base != pending_starbases_.end();
            if (lost_base) pending_starbases_.erase(base);
        }
    }
    if (relevant(after)) {
        if (all_units) ++count_of(after->owner);
        else if (impl_->land || std::binary_search(rules.contenders.begin(), rules.contenders.end(), after->owner)) {
            const auto position = std::lower_bound(pending_starbases_.begin(), pending_starbases_.end(), after->entity_id,
                [](const StarbaseEntry& entry, const EntityId id) { return entry.unit < id; });
            pending_starbases_.insert(position, StarbaseEntry{after->entity_id, after->owner});
        }
    }
    if (pending_outcome_) return;
    if (domination) {
        // LC-71: only an actual handoff arms or cancels. Births and removals just update the expiry roster.
        if (!lost_base || !before || !relevant(after) || before->entity_id != after->entity_id
            || before->owner == after->owner) return;
        auto relations = impl_->snapshot_players;
        apply_story_teams(relations);
        domination_transfer(pending_domination_, rules, relations, pending_starbases_,
            {after->entity_id, after->owner}, impl_->land->content.domination_services, &impl_->combat);
        note_domination_mark();
        return;
    }
    if (!evaluate || !before || (!all_units && !lost_base)) return;
    // TSW-09, WGS-18: while a super weapon sequence or the story holds the victory tests, record this one for the release.
    if (hold_victory_test(TswDeferredVictory{TswDeferredKind::unit, before->owner, before->entity_id})) return;
    victory_unit_test(before->owner, before->entity_id);
}

namespace {
// One unit test per owner (a second would repeat the first's answer); leader and station tests are all kept (TSW-09).
void record_deferred(std::vector<TswDeferredVictory>& list, const TswDeferredVictory& test) {
    if (test.kind == TswDeferredKind::unit && std::any_of(list.begin(), list.end(), [&](const TswDeferredVictory& held) {
            return held.kind == TswDeferredKind::unit && held.owner == test.owner;
        }))
        return;
    list.push_back(test);
}
} // namespace

bool session_detail::Tick::hold_victory_test(const TswDeferredVictory& test) {
    if (story_world_.victory_waits > 0) { record_deferred(story_world_.deferred, test); return true; }
    if (tsw_world_.victory_hold > 0) { tsw_defer_victory(test); return true; }
    return false;
}

void session_detail::Tick::run_victory_test(const TswDeferredVictory& test) {
    if (test.kind == TswDeferredKind::unit) victory_unit_test(test.owner, test.unit);
    else if (test.kind == TswDeferredKind::obliteration) victory_obliteration_test(test.owner);
    else victory_leader_test(test.owner, test.unit, test.kind);
}

// WST-45, WGS-18/32/130: the story battle's rewards, applied in command order.
void session_detail::Tick::story_command(const ScriptStoryPayload& command) {
    auto& story = story_world_;
    switch (command.action) {
    case StoryCommand::resume_arrival:
        story.opening_released = true; // OA-05; the held arrivals advance from the next step
        return;
    case StoryCommand::victory_wait:
        if (story.victory_waits < std::numeric_limits<std::uint32_t>::max()) ++story.victory_waits;
        return;
    case StoryCommand::victory_release: {
        // WGS-32: decrement, clamped at zero; at zero the held tests run again in order, and the list is dropped.
        if (story.victory_waits == 0 || --story.victory_waits > 0) return;
        auto held = std::move(story.deferred);
        story.deferred.clear();
        for (const auto& test : held) if (!hold_victory_test(test)) run_victory_test(test);
        return;
    }
    case StoryCommand::victory: {
        // WGS-130/133: every story wait goes without running or dropping the held tests; then the story's own condition decides
        // the battle for the player, unless a result is already pending (WGS-30: the first pending result stands).
        story.victory_waits = 0;
        if (pending_outcome_) return;
        if (!impl_->teams.contains(command.player)) return;
        const auto delay = command.flag ? story_quiet_victory_frames : story_victory_frames;
        pending_outcome_ = BattleOutcome{VictoryCondition::story_forced, command.player, current_team(command.player), tick,
            invalid_entity_id, tick + delay};
        pending_victory_event_ = Event{tick, EventKind::victory, command.player, 0, invalid_entity_id};
        return;
    }
    case StoryCommand::ability_lock:
        // WST-41: the named lock the battle's plot sets; live units read it at their next use.
        if (const auto* profile = impl_->abilities.find(command.type))
            radar_dirty_ = set_named_ability_lock(named_ability_locks_, command.player, *profile, command.ability, command.flag)
                || radar_dirty_;
        return;
    case StoryCommand::retreat: {
        auto& blocked = story.retreat_blocked;
        const auto at = std::lower_bound(blocked.begin(), blocked.end(), command.player);
        const bool present = at != blocked.end() && *at == command.player;
        if (command.flag && !present) blocked.insert(at, command.player);
        else if (!command.flag && present) blocked.erase(at);
        return;
    }
    case StoryCommand::reinforcements: {
        auto& blocked = story.reinforcement_blocked;
        const auto at = std::lower_bound(blocked.begin(), blocked.end(), command.player);
        const bool present = at != blocked.end() && *at == command.player;
        if (command.flag && !present) blocked.insert(at, command.player);
        else if (!command.flag && present) blocked.erase(at);
        return;
    }
    case StoryCommand::fog:
        story.fog_off = command.flag; // the fog grids take the switch with this tick's fog service
        return;
    case StoryCommand::switch_control:
    case StoryCommand::change_owner:
        return; // handled in the command loop
    }
}

// TL-24: Make_Ally puts `other` on `player`'s current team; Make_Enemy puts it back on its battle-start team, or on a team of
// its own (one above every battle-start team, plus its identity) when that is `player`'s team. A player back on its start
// team leaves the list.
void session_detail::Tick::stance_command(const ScriptStancePayload& stance) {
    // The team change below still drives shared vision and team victory. A seatless
    // pair also has a stance of its own, even when the team change is a no-op.
    const auto seatless = [&](PlayerId id) {
        return std::any_of(impl_->setup.players.begin(), impl_->setup.players.end(),
            [&](const Player& p) { return p.player_id == id && !p.commandable(); });
    };
    if (seatless(stance.player) || seatless(stance.other)) {
        if (!pending_stances_) pending_stances_ = impl_->combat.script_stances;
        (*pending_stances_)[{stance.player, stance.other}] = stance.ally;
    }
    auto& teams = story_world_.teams;
    const auto start_team = [&](const PlayerId id) {
        for (const auto& row : impl_->setup.players) if (row.player_id == id) return row.team_id;
        return TeamId{};
    };
    const auto current = [&](const PlayerId id) {
        const auto at = std::lower_bound(teams.begin(), teams.end(), id, [](const StoryTeam& row, PlayerId value) { return row.player < value; });
        return at != teams.end() && at->player == id ? at->team : start_team(id);
    };
    TeamId team = current(stance.player);
    if (!stance.ally) {
        team = start_team(stance.other);
        if (team == current(stance.player)) {
            TeamId highest{};
            for (const auto& row : impl_->setup.players) highest = std::max(highest, row.team_id);
            team = static_cast<TeamId>(highest + 1 + stance.other);
        }
    }
    const auto at = std::lower_bound(teams.begin(), teams.end(), stance.other, [](const StoryTeam& row, PlayerId value) { return row.player < value; });
    const bool present = at != teams.end() && at->player == stance.other;
    if (team == start_team(stance.other)) { if (present) teams.erase(at); }
    else if (present) at->team = team;
    else teams.insert(at, StoryTeam{stance.other, team});
}

void session_detail::Tick::apply_story_teams(std::vector<SnapshotPlayer>& players) const {
    if (!impl_->setup.story) return;
    for (auto& player : players) {
        player.team_id = TeamId{};
        for (const auto& row : impl_->setup.players) if (row.player_id == player.player_id) player.team_id = row.team_id;
        for (const auto& row : story_world_.teams) if (row.player == player.player_id) player.team_id = row.team;
    }
}

TeamId session_detail::Tick::current_team(const PlayerId player) const {
    for (const auto& row : story_world_.teams) if (row.player == player) return row.team;
    return impl_->teams.at(player);
}

std::span<const Player> session_detail::Tick::current_players(std::vector<Player>& scratch) const {
    if (story_world_.teams.empty()) return impl_->setup.players;
    scratch = impl_->setup.players;
    for (auto& player : scratch) player.team_id = current_team(player.player_id);
    return scratch;
}

void session_detail::Tick::tsw_defer_victory(const TswDeferredVictory& test) {
    // Nothing is ever dropped, and the list stays small without a cap. A unit test reads only the loser's owner and the
    // state at the release, so a second unit entry for the same owner repeats the first one's answer: one per owner is
    // the same decision, and the first entry names the deciding unit as the full list would. Leader and station
    // entries are one per destroyed leader or station (each entity is destroyed once) and are all kept.
    if (test.kind == TswDeferredKind::unit
        && std::any_of(tsw_world_.deferred.begin(), tsw_world_.deferred.end(), [&](const TswDeferredVictory& held) {
               return held.kind == TswDeferredKind::unit && held.owner == test.owner;
           }))
        return;
    tsw_world_.deferred.push_back(test);
}

void session_detail::Tick::victory_leader_test(const PlayerId owner, const EntityId unit, const TswDeferredKind kind) {
    if (pending_outcome_) return;
    const auto& rules = impl_->victory;
    const auto lost_team = current_team(owner);
    const auto winner = std::find_if(rules.contenders.begin(), rules.contenders.end(), [&](const auto player) {
        return current_team(player) != lost_team;
    });
    if (winner == rules.contenders.end()) return;
    const auto condition = kind == TswDeferredKind::leader ? VictoryCondition::enemy_leader_destroyed : VictoryCondition::campaign_station_destroyed;
    pending_outcome_ = BattleOutcome{condition, *winner, current_team(*winner), tick, unit, tick + victory_countdown_frames};
    pending_victory_event_ = Event{tick, EventKind::victory, *winner, 0, unit};
}

void session_detail::Tick::victory_obliteration_test(const PlayerId winner) {
    // TSW-17: a story-triggered victory for the super weapon's owner. It has no predicate, so it always succeeds unless a
    // result is already pending (WGS-30).
    if (pending_outcome_) return;
    pending_outcome_ = BattleOutcome{VictoryCondition::story_forced, winner, current_team(winner), tick, invalid_entity_id,
        tick + obliteration_victory_frames};
    pending_victory_event_ = Event{tick, EventKind::victory, winner, 0, invalid_entity_id};
}

void session_detail::Tick::victory_unit_test(const PlayerId owner, const EntityId unit) {
    if (pending_outcome_) return;
    const auto& rules = impl_->victory;
    const bool all_units = rules.condition == VictoryCondition::all_enemy_units_destroyed;
    std::vector<Player> scratch;
    const auto players = current_players(scratch); // TL-24: a story alliance counts
    std::optional<PlayerId> winner;
    if (all_units) {
        std::array<OwnerUnitCount, max_players> counts{};
        for (std::size_t index = 0; index < impl_->setup.players.size(); ++index) {
            counts[index] = {impl_->setup.players[index].player_id, victory_counts_[index]};
        }
        winner = all_units_destroyed_winner(rules, players, owner,
            std::span<const OwnerUnitCount>{counts.data(), impl_->setup.players.size()});
    } else if (rules.condition == VictoryCondition::control_point_domination) {
        if (!impl_->land || (!rules.installed_players.empty()
            && !std::binary_search(rules.installed_players.begin(), rules.installed_players.end(), owner))) return;
        auto relations = impl_->snapshot_players;
        apply_story_teams(relations);
        if (domination_control(rules, relations, pending_starbases_, owner, invalid_entity_id, &impl_->combat)) winner = owner;
    } else if (rules.condition == VictoryCondition::enemy_hq_destroyed
        || rules.condition == VictoryCondition::enemy_base_components_destroyed) {
        const auto lost = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(),
            [&](const Player& player) { return player.player_id == owner; });
        // TL-24: who is hostile now, a story stance change of this tick included.
        auto hostility = impl_->snapshot_players;
        apply_story_teams(hostility);
        if (lost != impl_->setup.players.end()) for (const auto candidate : rules.contenders) {
            const auto player = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(),
                [&](const Player& entry) { return entry.player_id == candidate; });
            if (player == impl_->setup.players.end() || !players_hostile(hostility, candidate, lost->player_id, &impl_->combat)
                || (!rules.installed_players.empty() && !std::binary_search(rules.installed_players.begin(), rules.installed_players.end(), candidate))) continue;
            const bool enemy = std::any_of(pending_starbases_.begin(), pending_starbases_.end(), [&](const StarbaseEntry& base) {
                const auto holder = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(),
                    [&](const Player& entry) { return entry.player_id == base.owner; });
                return holder != impl_->setup.players.end()
                    && players_hostile(hostility, candidate, holder->player_id, &impl_->combat);
            });
            if (!enemy) { winner = candidate; break; }
        }
    } else {
        winner = starbase_destroyed_winner(rules, players, owner, pending_starbases_);
    }
    if (winner) {
        pending_outcome_ = BattleOutcome{rules.condition, *winner, current_team(*winner), tick,
            unit, tick + rules.countdown_frames};
        pending_victory_event_ = Event{tick, EventKind::victory, *winner, 0, unit};
    }
}

core::Result<void> session_detail::Tick::finalize() {
    const auto& arrivals = staging_.value().arrivals.value();
    const auto& combat_events = targets_.value().combat_events.value();
    auto& survivors = surviving_.value().survivors.value();
    const auto& world = targets_.value().world.value();
    const auto& view = world.value();
    finalized_.emplace();
    if (auto result = finalize_departures(); !result) return result;
    if (auto result = finalize_defences(); !result) return result;
    std::vector<UnitState> positions;
    positions.reserve(survivors.size());
    Impl::DisabledReveals disabled;
    for (const auto& unit : survivors) {
        positions.push_back(unit.state);
        disabled.add(unit);
    }

    // Visibility phase: after every per-unit system, workers read one sensor field built
    // from the tick's final positions and fill the same disjoint slots.
    // WR-35/39: only the few active arrivals supply disabled IDs; the field's existing
    // observer build filters them. Model visibility at 35 never enables a sensor.
    // WR-43: the disabled service never releases what the creation frame marked at the drop point,
    // so the fog grid keeps that circle (the arrivals map is ascending by ID).
    // TL-29: a script's switches join them.
    disabled.close(arrivals);
    const auto& disabled_revealers = disabled.ids;
    const auto& held_reveals = disabled.held;
    auto field = SensorField::build_for_tick(impl_->setup.players, positions, impl_->sensors, disabled_revealers,
        bonuses_->command_ledger ? bonuses_->command_ledger->reveal_multipliers : impl_->command_ledger.reveal_multipliers,
        fighters_.value().squadrons.value(), impl_->fog.has_value());
    if (!field) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
            "tick " + std::to_string(tick) + ": " + field.error().message));
    }
    const auto& sensing = field.value();
    if (auto result = finalize_fog(positions, sensing, held_reveals, combat_events, view); !result) return result;
    if (auto result = finalize_visibility(positions, sensing, disabled_revealers); !result) return result;
    return finalize_outcomes();
}

core::Result<void> session_detail::Tick::finalize_departures() {
    auto& survivors = surviving_.value().survivors.value();
    auto& instances = systems_.value().instances.value();
    auto& basic_ai = finalized_->basic_ai.emplace(impl_->basic_ai);
    auto& controls = finalized_->departure_controls.emplace(impl_->departure_controls);
    if (impl_->setup.departure_policy && !pending_quits_.empty()) {
        // MP-37: deactivate controllers at the frame tail; transfer objects without
        // killing them. Human priority precedes AI priority in ascending player lookup.
        const auto& humans = impl_->setup.departure_policy->humans;
        const auto active = [&](PlayerId player) {
            const auto left = [player](const PlayerQuit& quit) { return quit.player == player; };
            return std::none_of(impl_->quits.begin(), impl_->quits.end(), left)
                && std::none_of(pending_quits_.begin(), pending_quits_.end(), left);
        };
        std::map<PlayerId, PlayerId> recipients;
        for (const auto& quit : pending_quits_) {
            PlayerId recipient{};
            for (const bool human : {true, false}) {
                for (const auto& player : impl_->setup.players)
                    if (player.commandable() && active(player.player_id)
                        && impl_->allied(quit.player, player.player_id)
                        && std::binary_search(humans.begin(), humans.end(), player.player_id) == human) {
                        recipient = player.player_id;
                        break;
                    }
                if (recipient != 0) break;
            }
            controls.push_back({quit.player, recipient ? recipient : quit.player, quit.tick, recipient == 0});
            if (recipient) recipients.emplace(quit.player, recipient);
            else if (!std::binary_search(basic_ai.begin(), basic_ai.end(), quit.player))
                basic_ai.insert(std::lower_bound(basic_ai.begin(), basic_ai.end(), quit.player), quit.player);
        }
        if (!recipients.empty()) {
            // ADR-020: one event key per current root, including births earlier in this frame.
            std::map<EntityId, EntityId> controller_roots;
            if (impl_->setup.controllers) for (const auto& group : fighters_.value().squadrons.value()) {
                controller_roots.emplace(group.container, group.container);
                for (const auto member : group.members) controller_roots.emplace(member, group.container);
            }
            std::vector<std::optional<UnitState>> before(survivors.size());
            std::vector<std::optional<core::Diagnostic>> errors(tick_partition_count);
            std::vector<CombatBonuses> categories(tick_partition_count * impl_->bonus_categories.size());
            std::map<EntityId, TypeId> containers;
            for (const auto& account : staging_->ledgers.value()) for (const auto& held : account.completed) {
                const auto host = std::lower_bound(survivors.begin(), survivors.end(), held.station,
                    [](const LiveUnit& unit, EntityId id) { return unit.state.entity_id < id; });
                if (host != survivors.end() && host->state.entity_id == held.station)
                    containers.emplace(held.station, host->state.type_id);
            }
            const auto transferred = executor.execute_phase("departure-transfer", tick_partition_count,
                [&](std::size_t partition) {
                    const auto range = partition_range(partition, survivors.size());
                    for (auto index = range.begin; index < range.end; ++index) {
                        auto& unit = survivors[index];
                        const auto recipient = recipients.find(unit.state.owner);
                        if (recipient == recipients.end()) continue;
                        before[index] = unit.state;
                        const auto scratch = std::span(categories).subspan(
                            partition * impl_->bonus_categories.size(), impl_->bonus_categories.size());
                        const auto bonuses = impl_->command_bonuses_for(unit, impl_->command_ledger,
                            staging_->ledgers.value(), containers, scratch, nullptr, true, recipient->second);
                        const auto root = controller_roots.find(unit.state.entity_id);
                        auto changed = impl_->transfer_owner(unit, recipient->second, bonuses,
                            root != controller_roots.end() ? root->second : unit.state.entity_id);
                        if (!changed) { errors[partition] = changed.error(); break; }
                        instances[index].owner = recipient->second;
                        instances[index].controller_seat = unit.state.controller_seat;
                        instances[index].control = unit.state.control;
                    }
                });
            if (!transferred) return transferred;
            for (const auto& error : errors) if (error) return core::Result<void>::failure(*error);
            // Sparse ordered notifications reconcile victory accounting after worker writes.
            for (std::size_t index = 0; index < before.size(); ++index)
                if (before[index]) {
                    impl_->adjust_owned(*before[index], false);
                    impl_->adjust_owned(survivors[index].state, true);
                    if (auto share = staging_->shares.value().find(survivors[index].state.entity_id);
                        share != staging_->shares.value().end()) share->second.owner = survivors[index].state.owner;
                    track_victory_change(&*before[index], &survivors[index].state, false);
                }
        }
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::finalize_defences() {
    auto& survivors = surviving_.value().survivors.value();
    // WBR-05: a lock or a held upgrade that changed in this tick can switch a modifier without a unit coming or going. These
    // rows are player entries only, so no unit's own bonuses change with them.
    if ((radar_dirty_ || bonuses_->sources_changed.value()) && impl_->switches_modifiers()) {
        auto ledger = impl_->update_command_ledger(survivors, impl_->next_id, executor, &staging_->ledgers.value(), {},
            &named_ability_locks_);
        if (!ledger) return core::Result<void>::failure(ledger.error());
        bonuses_->command_ledger = std::move(ledger).value();
    }
    if (radar_dirty_) {
        auto radar = impl_->publish_named_abilities(survivors, named_ability_locks_,
            radar_roster_ ? *radar_roster_ : impl_->radar_roster, executor);
        if (!radar) return core::Result<void>::failure(radar.error());
        finalized_->players = std::move(radar).value();
    } else finalized_->players = impl_->snapshot_players;
    apply_story_teams(*finalized_->players); // TL-24: combat and presentation read the stance changes from here
    if (!projectile_defence_order_.empty()) {
        std::vector<std::uint8_t> registered(survivors.size()), jammer_only(survivors.size());
        const auto prepared = executor.execute_phase("projectile-defence-lifecycle", tick_partition_count,
            [&](const std::size_t partition) {
            const auto range = partition_range(partition, survivors.size());
            for (auto slot = range.begin; slot < range.end; ++slot) {
                const auto& unit = survivors[slot];
                const auto* combat = impl_->combat.find(unit.state.type_id);
                if (!combat || (unit.durability && unit.durability->hull.raw() <= 0)) continue;
                const auto* ability = impl_->abilities.find(unit.state.type_id);
                bool nested_registered = false;
                bool nested_jammer = false;
                if (ability && unit.abilities) for (std::size_t i = 0; i < ability->special.size(); ++i) {
                    if (ability->special[i].kind != SpecialAbilityKind::sensor_jamming) continue;
                    nested_jammer = true;
                    const auto& state = unit.abilities->special.slots[i];
                    nested_registered = nested_registered || state.jammer_registered;
                }
                const bool static_source = (combat->passive_missile_shield_radius.raw() > 0
                    || (ability && ability_slot(*ability, AbilityKind::missile_shield)));
                const auto jammer = ability ? ability_slot(*ability, AbilityKind::sensor_jamming) : std::nullopt;
                const bool active_jammer = nested_registered || (!nested_jammer && jammer && unit.abilities
                    && ability->abilities[*jammer].gui_activated_ability_name.empty()
                    && unit.abilities->slots[*jammer].active);
                registered[slot] = static_source || active_jammer ? 1U : 0U;
                jammer_only[slot] = active_jammer && !static_source ? 1U : 0U;
            }
        });
        if (!prepared) return prepared;
        if (std::none_of(jammer_only.begin(), jammer_only.end(), [](const auto value) { return value != 0; })) {
            projectile_defence_order_.clear(); // static creation order needs no additional state
        } else {
            std::vector<EntityId> retained;
            for (std::size_t slot = 0; slot < survivors.size(); ++slot)
                if (registered[slot]) retained.push_back(survivors[slot].state.entity_id);
            std::erase_if(projectile_defence_order_, [&](const EntityId id) {
                return !std::binary_search(retained.begin(), retained.end(), id);
            });
            // New static sources append after already registered jammers; their IDs
            // follow creation order. Activation notifications already retained command order.
            for (const auto id : retained)
                if (std::find(projectile_defence_order_.begin(), projectile_defence_order_.end(), id) == projectile_defence_order_.end())
                    projectile_defence_order_.push_back(id);
        }
    }
    return core::Result<void>::success();
}

core::Result<void> TacticalSession::Impl::append_ability_revealers(std::vector<FogRevealer>& revealers,
    const PartitionExecutor& executor) const {
    if (ability_spawns.empty()) return core::Result<void>::success();
    std::array<std::vector<FogRevealer>, tick_partition_count> projectile_revealers;
    const auto gathered = executor.execute_phase("projectile-reveal-sources", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, ability_spawns.size());
        for (auto index = range.begin; index < range.end; ++index) {
            const auto& spawn = ability_spawns[index];
            if (spawn.detonated || spawn.kind != AbilityKind::fow_reveal_ping) continue;
            const auto* profile = spawn_profile(spawn.type);
            if (!profile || !profile->reveal_range) continue;
            // WFP-01: distinct source identity, owner team only, through the ordinary fog service.
            projectile_revealers[partition].push_back({spawn.id | (std::uint64_t{1} << 63), spawn.owner,
                spawn.position, *profile->reveal_range, profile->dense_reveal_multiplier});
        }
    });
    if (!gathered) return gathered;
    for (const auto& part : projectile_revealers) revealers.insert(revealers.end(), part.begin(), part.end());
    std::sort(revealers.begin(), revealers.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return core::Result<void>::success();
}

std::optional<PlayerId> session_detail::Tick::overwhelming_odds() const {
    const auto& setup = impl_->setup;
    if (!impl_->fog || !setup.campaign || !setup.campaign->network_conflict || tick % overrun_sample_frames != 0) return std::nullopt;
    const auto& rules = impl_->fog->rules();
    if (rules.overrun_multiple.raw() <= 0 || tick < rules.overrun_first_frame) return std::nullopt;
    const auto& conflict = *setup.campaign->network_conflict;
    if (conflict.overrun_off || setup.story) return std::nullopt;
    // The rating of a squadron's container is the sum of its craft, so the craft are left out.
    std::vector<EntityId> craft;
    for (const auto& group : fighters_.value().squadrons.value()) craft.insert(craft.end(), group.members.begin(), group.members.end());
    std::sort(craft.begin(), craft.end());
    const auto& relevant = impl_->victory.relevant_types;
    math::Fixed invader{}, defender{};
    for (const auto& unit : surviving_.value().survivors.value()) {
        const auto& state = unit.state;
        // Each side counts its own objects only: an ally's or a neutral owner's add to neither.
        if (state.owner != conflict.invader && state.owner != conflict.defender) continue;
        // What is destroyed and only waits for its deletion no longer counts. A death clone is drawn by the view and is never an
        // object of the battle.
        if (unit.durability && unit.durability->hull.raw() <= 0) continue;
        if (!std::binary_search(relevant.begin(), relevant.end(), state.type_id)
            || std::binary_search(craft.begin(), craft.end(), state.entity_id)) continue;
        const auto rating = impl_->abilities.combat_rating(state.type_id);
        if (rating.raw() <= 0) continue;
        auto& power = state.owner == conflict.invader ? invader : defender;
        const auto sum = math::add(power, rating);
        power = sum ? sum.value() : math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    }
    const bool invader_leads = invader > defender;
    if (!overwhelms(invader_leads ? invader : defender, invader_leads ? defender : invader, rules.overrun_multiple)) return std::nullopt;
    const auto leader = invader_leads ? conflict.invader : conflict.defender;
    // Once for each side: a reveal that was taken back since does not come again.
    return impl_->fog->overrun_marked(leader) ? std::nullopt : std::optional(leader);
}

core::Result<void> session_detail::Tick::finalize_fog(const std::vector<UnitState>& positions,
    const SensorField& sensing, const std::vector<Impl::HeldReveal>& held_reveals,
    const std::vector<CombatEvent>& combat_events, const detail::CombatWorld& view) {
    // Fog cells (#274): the grids due this tick are serviced, then revealers release and mark
    // their circles, from the same final positions.
    // A transactional view of the session's shared rows: pointer metadata only, never grids.
    // Keeping the old rows until visibility succeeds also preserves failed-tick atomicity.
    auto& fog = finalized_.value().fog.emplace();
    if (impl_->fog && impl_->fog_spare) {
        // The grids of the tick before: assigning takes over the rows replaced since.
        fog = std::move(impl_->fog_spare);
        impl_->fog_spare.reset();
        *fog = *impl_->fog;
    } else if (impl_->fog) fog.emplace(*impl_->fog);
    if (fog) {
        fog->set_switched_off(story_world_.fog_off); // WST-42: the grids keep marking underneath
        for (const auto& change : pending_reveals_) {
            if (auto revealed = fog->apply_reveal(change, executor); !revealed) return revealed;
        }
        if (const auto leader = overwhelming_odds()) {
            if (auto revealed = fog->reveal_all(*leader, executor); !revealed) return revealed;
            fog->mark_overrun(*leader);
            impacts_.value().events.value().push_back(Event{tick, EventKind::overwhelming_odds, *leader});
        }
        // V-19 (#495): each shot of a revealing unit shows its shooter to the owner of the unit it
        // fired at, from where it fired. One entry per shot in event order, read serially: the
        // shots are few and their order is the commit order.
        std::vector<FogFlash> flashes;
        for (const auto& event : combat_events) {
            if (event.kind != CombatEventKind::weapon_fired) {
                continue;
            }
            const auto* shooter = view.find(event.shooter);
            const auto* target = view.find(event.target);
            if (shooter == nullptr || target == nullptr || !sensing.reveal_range(shooter->type_id)) {
                continue;
            }
            const auto* profile = sensing.profile(shooter->type_id);
            const auto x = math::add(shooter->position.x, profile->flash_offset.x);
            const auto y = math::add(shooter->position.y, profile->flash_offset.y);
            if (!x || !y) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
                "fire reveal centre exceeds the coordinate range"));
            flashes.push_back(FogFlash{target->owner, {x.value(), y.value(), shooter->position.z}, profile->flash_radius});
        }
        auto revealers = Impl::revealers(sensing, positions, held_reveals);
        if (auto appended = impl_->append_ability_revealers(revealers, executor); !appended) return appended;
        std::array<PlayerId,max_players> forced{}; std::size_t forced_count{};
        if (impl_->tracks_player_reveal() && (impl_->fog_modifiers_dirty || bonuses_->command_ledger)) {
            const auto current=impl_->fog_multipliers(bonuses_->command_ledger ? *bonuses_->command_ledger : impl_->command_ledger);
            for(std::size_t i=0;i<impl_->setup.players.size();++i) if(current[i]!=impl_->last_fog_multipliers[i]) forced[forced_count++]=impl_->setup.players[i].player_id;
            finalized_->fog_multipliers=current;
        }
        // V-04: a circle reveals for its owner's allies as the story stance stands now (TL-24).
        std::vector<Player> scratch;
        const auto teams = current_players(scratch);
        const auto advanced = fog->advance(tick, true, revealers, executor, flashes,
            std::span<const PlayerId>(forced.data(),forced_count), teams);
        if (!advanced) {
            return core::Result<void>::failure(advanced.error());
        }
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::finalize_visibility(const std::vector<UnitState>& positions,
    const SensorField& sensing, const std::vector<EntityId>& disabled_revealers) {
    auto& fog = finalized_.value().fog.value();
    auto& survivors = surviving_.value().survivors.value();
    auto& instances = systems_.value().instances.value();
    const auto& spins = fighters_.value().spins.value();
    const auto& arrivals = staging_.value().arrivals.value();
    const FogCells* cells = fog ? &*fog : nullptr;
    // Spinning craft (#447) are seen like their owner's units at their spin positions.
    auto& spinning = finalized_.value().spinning.emplace(spins.size());
    std::vector<std::optional<core::Diagnostic>> spin_pose_errors(spins.size());
    const auto sensed = executor.execute_phase("visibility", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, positions.size());
        for (auto index = range.begin; index < range.end; ++index) {
            // FS-09/FD-06: completed removal detaches the held ship target at
            // frame end, including deaths after targeting. The next admitted
            // turn therefore starts without it; keep every scan/weapon clock.
            // Read the immutable final identities and write only this survivor.
            auto& combat = survivors[index].combat;
            if (combat && combat->attack_target != invalid_entity_id) {
                const auto target = std::lower_bound(positions.cbegin(), positions.cend(), combat->attack_target,
                    [](const UnitState& unit, const EntityId id) { return unit.entity_id < id; });
                if (target == positions.cend() || target->entity_id != combat->attack_target) {
                    combat->attack_target = invalid_entity_id;
                    combat->attack_hardpoint = no_hardpoint;
                    combat->direct = false;
                }
            }
            instances[index].visible_to = impl_->visible_to(sensing, cells, positions[index].owner, positions[index].position,
                positions[index].type_id, positions[index].rotation);
            instances[index].reveal_range = std::binary_search(disabled_revealers.begin(), disabled_revealers.end(), positions[index].entity_id)
                ? std::nullopt : sensing.reveal_range(positions[index].type_id, positions[index].owner, positions[index].entity_id);
        }
        const auto spun = partition_range(partition, spins.size());
        for (auto index = spun.begin; index < spun.end; ++index) {
            const auto& spin = spins[index];
            auto rotation = spin_rotation(spin);
            if (!rotation) {
                spin_pose_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                    "tick " + std::to_string(tick) + " spinning craft " + std::to_string(spin.unit) + ": "
                        + rotation.error().message);
                continue;
            }
            auto transform = math::to_matrix(rotation.value(), spin.position);
            if (!transform) {
                spin_pose_errors[index] = detail::diagnostic(diagnostic_codes::worker_failure,
                    "tick " + std::to_string(tick) + " spinning craft " + std::to_string(spin.unit) + ": "
                        + transform.error().message);
                continue;
            }
            spinning[index] = SpinningCraft{spin.unit, spin.type, spin.owner, transform.value(), spin.roll, spin.pitch,
                spin.yaw, impl_->visible_to(sensing, cells, spin.owner, spin.position, spin.type, rotation.value())};
        }
    });
    if (!sensed) {
        return core::Result<void>::failure(sensed.error());
    }
    for (auto& error : spin_pose_errors) {
        if (error) {
            return core::Result<void>::failure(std::move(*error));
        }
    }
    // #530 PU-36, PU-37: an arriving unit's instance carries its arrival frame; while hidden only
    // its own team sees it. Serial over the arrivals.
    for (const auto& [id, arrival] : arrivals) {
        const auto found = std::lower_bound(positions.begin(), positions.end(), id,
            [](const UnitState& unit, const EntityId value) { return unit.entity_id < value; });
        if (found == positions.end() || found->entity_id != id) continue;
        auto& instance = instances[static_cast<std::size_t>(found - positions.begin())];
        instance.arrival = arrival.frame;
        instance.arrival_exit = arrival.exit;
        instance.arrival_scripted = arrival.scripted;
        instance.arrival_opening = arrival.opening;
        if (arrival.frame == arrival_visible_frame) {
            // WR-37: retain the authored cue's pose/visibility without changing simulation events.
            pending_economy_cues_.push_back({found->owner, found->type_id, tick,
                BattleEconomyCue::Kind::arrival, found->position, instance.visible_to});
        }
        if (arrival.frame < arrival_shown_frame(arrival)) {
            const auto team = impl_->teams.at(found->owner);
            std::uint64_t mask = 0;
            for (std::size_t index = 0; index < impl_->setup.players.size(); ++index) {
                if (impl_->setup.players[index].team_id == team) mask |= std::uint64_t{1} << index;
            }
            instance.visible_to = mask;
        }
    }
    // TL-22: a departing unit's first flight frame plays its jump sound where it stood before that frame's step. The
    // flight keeps the unit's facing, so that point is one step back from where the step took it.
    for (const auto& [id, departure] : staging_.value().departures) {
        if (departure.frames_left + 1U != departure_frames) continue;
        const auto found = std::lower_bound(positions.begin(), positions.end(), id,
            [](const UnitState& unit, const EntityId value) { return unit.entity_id < value; });
        if (found == positions.end() || found->entity_id != id) continue;
        const auto stepped = impl_->departure_step(*found);
        if (!stepped) return core::Result<void>::failure(stepped.error());
        auto start = found->position;
        math::Fixed dx, dy;
        if (!math::try_subtract(stepped.value().x, found->position.x, dx) || !math::try_subtract(stepped.value().y, found->position.y, dy)
            || !math::try_subtract(start.x, dx, start.x) || !math::try_subtract(start.y, dy, start.y))
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::worker_failure, "departure start is out of range"));
        const auto& instance = instances[static_cast<std::size_t>(found - positions.begin())];
        pending_economy_cues_.push_back({found->owner, found->type_id, tick, BattleEconomyCue::Kind::departure_jump, start,
            instance.visible_to});
    }

    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::finalize_outcomes() {
    const auto& table = impl_->motion;
    auto& survivors = surviving_.value().survivors.value();
    const auto& rebuilt = tracked_.value().rebuilt.value();
    const auto& members_before = tracked_.value().members_before.value();
    const auto& frame = tracked_.value().frame.value();
    auto& events = impacts_.value().events.value();
    // A layer that a submission or a member change rebuilt this tick rolls from this frame.
    auto& anchors = finalized_.value().anchors.emplace(impl_->tracking_anchor);
    if (table.avoidance) {
        const auto members_after = layer_members(table, survivors);
        const auto in_layer = [](const std::vector<std::pair<std::size_t, EntityId>>& members, const std::size_t index) {
            std::vector<EntityId> ids;
            for (const auto& [layer, id] : members) {
                if (layer == index) ids.push_back(id);
            }
            return ids;
        };
        for (std::size_t index = 0; index < anchors.size(); ++index) {
            if (rebuilt[index] || in_layer(members_before, index) != in_layer(members_after, index)) anchors[index] = frame;
        }
    }

    if (victory_error_) return core::Result<void>::failure(*victory_error_);
    if (bounty_error_) return core::Result<void>::failure(*bounty_error_);
    finalized_.value().starbases.emplace(pending_starbases_);
    auto& outcome = finalized_.value().outcome.emplace(pending_outcome_);
    if (pending_victory_event_) events.push_back(*pending_victory_event_);

    // WBF-45: retain sparse notifications in delivery order for mounted scoring Lua.
    if (!pending_losses_.empty()) {
        auto& losses = finalized_.value().losses.emplace(*impl_->losses);
        losses.insert(losses.end(), pending_losses_.begin(), pending_losses_.end());
    }
    if (!pending_productions_.empty()) {
        auto& productions = finalized_.value().productions.emplace(*impl_->productions);
        productions.insert(productions.end(), pending_productions_.begin(), pending_productions_.end());
    }
    if (!pending_economy_cues_.empty()) {
        auto& cues = finalized_.value().economy_cues.emplace(*impl_->economy_cues);
        cues.insert(cues.end(), pending_economy_cues_.begin(), pending_economy_cues_.end());
    }
    auto& quits = finalized_.value().quits.emplace(impl_->quits);
    for (const auto& quit : pending_quits_) {
        const auto position = std::lower_bound(quits.begin(), quits.end(), quit.player,
            [](const PlayerQuit& entry, const PlayerId id) { return entry.player < id; });
        quits.insert(position, quit);
        // WBF-43: preserve a matured winner (and the first immediate quit result),
        // otherwise intentional local departure selects an enemy without a countdown.
        if (outcome && (outcome->end_tick <= tick || outcome->condition == VictoryCondition::intentional_quit)) continue;
        const auto active = [&](const PlayerId id) {
            return std::none_of(quits.begin(), quits.end(), [id](const PlayerQuit& entry) { return entry.player == id; });
        };
        const auto remaining = std::count_if(impl_->setup.players.begin(), impl_->setup.players.end(),
            [&](const Player& player) {
                // MP-38, LAN MVP owner policy: AI slots do not keep a one-human
                // network match open. Legacy local games retain controller counting.
                return player.commandable() && active(player.player_id)
                    && (!impl_->setup.departure_policy || std::binary_search(
                        impl_->setup.departure_policy->humans.begin(), impl_->setup.departure_policy->humans.end(), player.player_id));
            });
        const bool local_departure = !impl_->setup.departure_policy
            && std::binary_search(impl_->victory.humans.begin(), impl_->victory.humans.end(), quit.player);
        if (!local_departure && remaining >= 2) continue;
        const auto* leaving = impl_->player_of(quit.player);
        const auto enemy = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(), [&](const Player& player) {
            return player.commandable() && active(player.player_id) && player.team_id != leaving->team_id
                && (!impl_->setup.departure_policy || std::binary_search(
                    impl_->setup.departure_policy->humans.begin(), impl_->setup.departure_policy->humans.end(), player.player_id));
        });
        // WBF-43's unresolved fallback; ordinary two-player local skirmish finds its enemy above.
        auto winner = enemy != impl_->setup.players.end() ? enemy->player_id : quit.player;
        if (impl_->setup.departure_policy && enemy == impl_->setup.players.end() && remaining == 1) {
            const auto survivor = std::find_if(impl_->setup.players.begin(), impl_->setup.players.end(), [&](const Player& player) {
                return player.commandable() && active(player.player_id) && std::binary_search(
                    impl_->setup.departure_policy->humans.begin(), impl_->setup.departure_policy->humans.end(), player.player_id);
            });
            winner = survivor->player_id;
        }
        outcome = BattleOutcome{VictoryCondition::intentional_quit, winner, impl_->teams.at(winner), tick,
            invalid_entity_id, tick + 1U};
    }
    return core::Result<void>::success();
}

core::Result<void> session_detail::Tick::commit() {
    const auto& tick_work = gather_.value().tick_work.value();
    auto& minds = craft_prep_.value().minds.value();
    auto& crafts = staging_.value().crafts.value();
    auto& arrivals = staging_.value().arrivals.value();
    auto& ledgers = staging_.value().ledgers.value();
    auto& respawns = staging_.value().respawns.value();
    auto& shares = staging_.value().shares.value();
    auto& earners = staging_.value().earners.value();
    const auto& next_id = staging_.value().next_id.value();
    auto& collection = targets_.value().collection.value();
    const auto& next_projectile = flights_.value().next_projectile.value();
    auto& pending_blast_damage = impacts_.value().pending_blast_damage.value();
    auto& projectiles = impacts_.value().projectiles.value();
    const auto& due_end = commands_.value().due_end.value();
    const auto& initial_emplacements = metrics_.value().initial_emplacements.value();
    auto& survivors = surviving_.value().survivors.value();
    auto& spins = fighters_.value().spins.value();
    auto& squadrons = fighters_.value().squadrons.value();
    auto& spawners = fighters_.value().spawners.value();
    auto& fog = finalized_.value().fog.value();
    const auto& anchors = finalized_.value().anchors.value();
    auto& starbases = finalized_.value().starbases.value();
    const auto& outcome = finalized_.value().outcome.value();
    auto& quits = finalized_.value().quits.value();
    const auto& sources_changed = bonuses_.value().sources_changed.value();
    // WJM-02. Recheck only previously registered owners and this tick's activations.
    // The final slots account for multiple handlers, termination and removal in this tick.
    for (const auto& row : impl_->current_snapshot->jammers()) jammer_activations_.push_back(row.owner);
    if (!jammer_activations_.empty()) {
        std::sort(jammer_activations_.begin(), jammer_activations_.end());
        jammer_activations_.erase(std::unique(jammer_activations_.begin(), jammer_activations_.end()), jammer_activations_.end());
        for (const auto id : jammer_activations_) {
            const auto found = std::lower_bound(survivors.begin(), survivors.end(), id,
                [](const auto& unit, const EntityId value) { return unit.state.entity_id < value; });
            if (found != survivors.end() && found->state.entity_id == id) impl_->append_jammers(*found, jammer_views_);
        }
    }
    // Commit in stable-ID order. Sparse map journals restore their entries on earlier failures.
    committed_.emplace();
    auto& registry_component_writes = committed_.value().registry_component_writes.emplace();
    committed_.value().staged_map_copies.emplace(crafts.copied_elements() + minds.copied_elements() + spawners.copied_elements());
    mark("rebuild_registry", true);
    {
        core::tick_profile::Scope units_scope("serial.tactical.commit.units");
        if (const auto committed = impl_->commit_units(survivors, registry_component_writes, executor); !committed)
            return core::Result<void>::failure(committed.error());
    }
    committed_.value().registry_emplacements.emplace(impl_->registry_emplacement_count - initial_emplacements);
    mark("rebuild_registry", false);
    impl_->starbases = std::move(starbases);
    impl_->outcome = outcome;
    impl_->retreat_state = std::move(pending_retreat_);
    impl_->midbattle_solve = pending_midbattle_solve_;
    impl_->rng_state = pending_rng_;
    impl_->quits = std::move(quits);
    impl_->beacons = std::move(beacons_);
    impl_->basic_ai = std::move(finalized_->basic_ai.value());
    impl_->departure_controls = std::move(finalized_->departure_controls.value());
    if (finalized_.value().losses) impl_->losses = std::make_shared<const std::vector<BattleLoss>>(std::move(*finalized_.value().losses));
    if (finalized_.value().productions) impl_->productions = std::make_shared<const std::vector<BattleProduction>>(std::move(*finalized_.value().productions));
    if (finalized_.value().economy_cues) impl_->economy_cues = std::make_shared<const std::vector<BattleEconomyCue>>(std::move(*finalized_.value().economy_cues));
    impl_->tracking_anchor = anchors;
    impl_->squadrons = std::move(squadrons);
    impl_->free_garrisons = std::move(fighters_.value().free_garrisons.value());
    if (tick % 128 == 0) impl_->sweep_launch_carriers();
    impl_->launch_carriers.insert(fighters_->launched.begin(), fighters_->launched.end());
    impl_->tick_work = tick_work;
    {
        core::tick_profile::Scope journals_scope("serial.tactical.commit.journals");
        crafts.commit();
        minds.commit();
        spawners.commit();
        respawns.commit();
    }
    impl_->spins = std::move(spins);
    impl_->collection_spare = std::exchange(impl_->collection, std::move(collection));
    impl_->projectile_collection_spare = std::exchange(
        impl_->projectile_collection, std::move(targets_.value().projectile_collection.value()));
    impl_->next_id = next_id;
    impl_->manual_clocks = std::move(manual_clocks_);
    impl_->special_weapons = std::move(special_weapons_);
    impl_->special_disabled_by_hardpoint = std::move(special_disabled_by_hardpoint_);
    impl_->tsw_states = std::move(tsw_);
    impl_->tsw_world = std::move(tsw_world_);
    impl_->story_world = std::move(story_world_);
    if (pending_stances_) impl_->combat.script_stances = std::move(*pending_stances_);
    impl_->named_ability_locks = std::move(named_ability_locks_);
    if (radar_roster_) impl_->radar_roster = std::move(*radar_roster_);
    impl_->snapshot_players = std::move(finalized_->players.value());
    impl_->projectile_defence_order = std::move(projectile_defence_order_);
    impl_->ledgers = std::move(ledgers);
    if (bonuses_.value().command_ledger) impl_->command_ledger = std::move(*bonuses_.value().command_ledger);
    if (sources_changed && !impl_->bonus_categories.empty()) impl_->committed_bonus_profiles.swap(impl_->bonus_profiles);
    {
        core::tick_profile::Scope pad_scope("serial.tactical.commit.pad_journals");
        impl_->pad_stage.commit(impl_->pads);
        impl_->construction_stage.commit(impl_->construction);
    }
    impl_->arrivals = std::move(arrivals);
    impl_->departures = std::move(staging_->departures);
    impl_->sensor_jams = std::move(staging_->sensor_jams);
    if (staging_->pending_creations) impl_->pending_creations = std::move(*staging_->pending_creations);
    impl_->shares = std::move(shares);
    impl_->earners = std::move(earners);
    std::swap(impl_->fog, fog);
    impl_->fog_spare = std::move(fog);
    if (finalized_->fog_multipliers) { impl_->last_fog_multipliers=*finalized_->fog_multipliers; impl_->fog_modifiers_dirty=false; }
    impl_->projectiles = std::move(projectiles);
    impl_->pending_blast_damage = std::move(pending_blast_damage);
    impl_->next_projectile = next_projectile;
    for (auto iterator = impl_->pending.begin(); iterator != due_end; ++iterator) {
        const auto& searches = commands_->searches;
        const auto search = std::lower_bound(searches.begin(), searches.end(), iterator->first,
            [](const Commands::Search& entry, const CommandKey& key) { return entry.key < key; });
        if (search != searches.end() && search->key == iterator->first) {
            std::get<ReinforcePayload>(iterator->second.payload).position = search->result.position;
            impl_->reinforcement_search_results.insert_or_assign(
                std::pair{iterator->first.player_id, search->request.token}, search->result);
            impl_->reinforcement_searches.erase(iterator->first);
            // SAE-10: only a successful search becomes an ordinary recorded command.
            if (!search->result.valid) continue;
        }
        if (iterator->second.debug) {
            // DC-7 #8374: keep the execution's own result of a debug command (the announcement follows it, not a later look at
            // the tick's snapshot): applied unless this tick refused it.
            const auto& tick_events = impacts_.value().events.value();
            const auto& key = iterator->first;
            const bool refused = std::any_of(tick_events.begin(), tick_events.end(), [&](const Event& event) {
                return event.kind == EventKind::order_rejected && event.player == key.player_id && event.sequence == key.sequence;
            });
            if (!refused) impl_->debug_applied.insert(key);
        }
        impl_->executed.push_back(std::move(iterator->second));
    }
    impl_->pending.erase(impl_->pending.begin(), due_end);
    if (commands_->searched_layers && impl_->searched_tick(tick) == nullptr)
        impl_->searched_ticks.push_back({tick, *commands_->searched_layers});
    if (impl_->paused_frame_tick_open) {
        // #10201: the call-ins that ran in this tick's paused frame were recorded ahead of the tick's own commands; the record
        // keeps strict (tick, player, sequence) order. The debug tally re-reads the whole record.
        impl_->paused_frame_tick_open = false;
        const auto first = std::lower_bound(impl_->executed.begin(), impl_->executed.end(), tick,
            [](const PlayerCommand& command, const std::uint64_t value) { return command.key.tick < value; });
        std::stable_sort(first, impl_->executed.end(),
            [](const PlayerCommand& a, const PlayerCommand& b) { return a.key < b.key; });
        impl_->debug_scanned = 0;
        impl_->debug_use = {};
    }
    commit_object_turn();
    ++impl_->completed_tick;
    controller_committed_ = true;
    return core::Result<void>::success();
}

core::Result<TacticalTick> session_detail::Tick::finish() {
    const auto& reinforcement_work = gather_.value().reinforcement_work.value();
    const auto& dogfight_cone_tests = craft_prep_.value().dogfight_cone_tests.value();
    const auto& closing_squadrons = moved_.value().closing_squadrons.value();
    auto& combat_events = targets_.value().combat_events.value();
    const auto& projectile_candidates = flights_.value().projectile_candidates.value();
    const auto& projectile_exact_tests = flights_.value().projectile_exact_tests.value();
    const auto& blast_detonations = flights_.value().blast_detonations.value();
    const auto& blast_recipients_examined = flights_.value().blast_recipients_examined.value();
    const auto& production_census_visits = tracked_.value().production_census_visits.value();
    auto& events = impacts_.value().events.value();
    auto& diagnostics = commands_.value().diagnostics.value();
    // RFL-09: command diagnostics are initialized after projectile preparation.
    // Reduce only noncanonical staged messages here, in stable projectile order.
    if (flights_->path_diagnostics) for (auto& flight : flights_->flights.value()) {
        if (flight->path_diagnostic) diagnostics.push_back(std::move(*flight->path_diagnostic));
    }
    const auto& capture_index_bodies = systems_.value().capture_index_bodies.value();
    const auto& capture_prepare_bodies = systems_.value().capture_prepare_bodies.value();
    auto& instances = systems_.value().instances.value();
    const auto& capture_candidates = surviving_.value().capture_candidates.value();
    const auto& bonus_profile_evaluations = bonuses_.value().bonus_profile_evaluations.value();
    auto& spinning = finalized_.value().spinning.value();
    const auto& registry_component_writes = committed_.value().registry_component_writes.value();
    const auto& staged_map_copies = committed_.value().staged_map_copies.value();
    const auto& registry_emplacements = committed_.value().registry_emplacements.value();
    std::vector<AsteroidImpact> asteroid_impacts;
    std::uint64_t asteroid_queries = 0;
    std::uint64_t asteroid_candidates = 0;
    for (std::size_t slot = 0; slot < impl_->asteroid_scratch.impacts.size(); ++slot) {
        auto& impacts = impl_->asteroid_scratch.impacts[slot];
        asteroid_impacts.insert(asteroid_impacts.end(), std::make_move_iterator(impacts.begin()), std::make_move_iterator(impacts.end()));
        asteroid_queries += impl_->asteroid_scratch.queries[slot];
        asteroid_candidates += impl_->asteroid_scratch.examined[slot];
    }
    std::string hash;
    StateHash state_hash;
    std::shared_ptr<const std::vector<std::uint8_t>> state_bytes;
    if (impl_->hash_policy == StateHashPolicy::always) {
        auto bytes = std::make_shared<const std::vector<std::uint8_t>>(impl_->canonical_bytes(executor));
        if (impl_->state_bytes_kept) state_bytes = bytes;
        // A threaded hasher measures submission/backpressure here; its digest stays off-thread.
        core::tick_profile::Scope hash_profile_scope("serial.tactical.finish.hash");
        if (impl_->hasher) {
            state_hash = impl_->hasher->hash(std::move(bytes));
        } else {
            hash = sim::sha256_hex(*bytes);
            state_hash = StateHash(hash);
        }
    }
    core::tick_profile::Scope publication_profile("serial.tactical.finish.publication");
    // #424: the squadrons' targets for the world UI (presentation only, not hashed).
    std::vector<SquadronTarget> squadron_targets;
    {
        core::tick_profile::Scope targets_scope("serial.tactical.finish.squadron_targets");
        for (const auto& [container, mind] : impl_->minds) {
            if (mind.target != invalid_entity_id) {
                squadron_targets.push_back({container, mind.target, closing_squadrons.contains(container), mind.cell.has_value(), mind.joined,
                    mind.cell ? mind.cell->x : 0, mind.cell ? mind.cell->y : 0});
            }
        }
    }
    std::optional<core::tick_profile::Scope> snapshot_scope("serial.tactical.finish.snapshot");
    auto tsw_rows = impl_->tsw_views(instances);
    impl_->current_snapshot = std::make_shared<const TacticalSnapshot>(impl_->completed_tick, impl_->snapshot_players,
        std::move(instances), std::move(events), std::move(combat_events), impl_->projectiles, impl_->outcome,
        std::move(spinning), std::move(squadron_targets), impl_->squadrons,
        impl_->economy_views(impl_->ledgers, impl_->shares), impl_->pad_views(), impl_->quits, impl_->losses, impl_->productions,
        impl_->manual_clock_views(), impl_->economy_cues, impl_->ability_spawns, session_.retreat_views(), impl_->garrison_timer_views(), impl_->beacons, impl_->setup.controllers, std::move(tsw_rows), std::move(systems_->predicted_paths), impl_->scan_debug_use(), impl_->land_passenger_views(), impl_->land_beam_views(),
        impl_->land_cues, impl_->land_ability_runs(), impl_->initial_movement, impl_->movement_rules,
        std::vector<LandBaseShieldView>{}, std::move(jammer_views_),
        TacticalSnapshot::publish_stances(impl_->combat, impl_->current_snapshot.get()));
    snapshot_scope.reset();
    std::vector<std::pair<EntityId, PlayerId>> deaths;
    if (impl_->setup.first_free_entity_id) {
        deaths.reserve(loss_killers_.size() + despawned_.size());
        for (const auto& [id, entry] : loss_killers_) deaths.emplace_back(id, entry.second);
        // #8670: a script despawn is not a death; the campaign return reads the marker, never a final-blow owner. TL-22: a unit
        // that hyperspaced away carries the marker of its galactic link, kept or cut.
        for (const auto id : despawned_) {
            const auto departure = departed_.find(id);
            deaths.emplace_back(id, departure == departed_.end() ? despawned_marker : departure->second ? departed_marker : unlinked_marker);
        }
    }
    return core::Result<TacticalTick>::success(TacticalTick{
        impl_->completed_tick,
        std::move(hash),
        impl_->current_snapshot,
        std::move(diagnostics),
        projectile_candidates,
        projectile_exact_tests,
        dogfight_cone_tests,
        std::move(state_hash),
        registry_emplacements,
        registry_component_writes,
        staged_map_copies,
        production_census_visits,
        bonus_profile_evaluations,
        capture_candidates,
        capture_index_bodies,
        capture_prepare_bodies,
        0,
        blast_detonations,
        blast_recipients_examined,
        reinforcement_work.collision_queries,
        reinforcement_work.nanoseconds,
        reinforcement_work.rejections,
        std::move(asteroid_impacts),
        asteroid_queries,
        asteroid_candidates,
        std::move(deaths),
        std::move(object_turn_outcomes_),
        std::move(damage_changes_),
        std::move(state_bytes),
    });
}

} // namespace eawr::sim::tactical
