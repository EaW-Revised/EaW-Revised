#include "game_session_impl.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/debug_console_verbs.hpp"
#include "eawr/vfs/vfs.hpp"
#include "game_session_diagnostic.hpp"
#include "checkpoint_owner_internal.hpp"
#include "battle_return_internal.hpp"
#include "story_battle.hpp"
#include "eawr/campaign/invasion_offer.hpp"
#include "eawr/campaign/joiner_retreat.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/stayout_orders.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/work_counters.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/sim/galactic/debug_console.hpp"

#include <algorithm>
#include <charconv>
#include <array>
#include <exception>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <set>
#include <tuple>
#include <utility>

namespace eawr::campaign {
using game_session_detail::fail;
namespace {
// TL-20: a story battle's Reinforce_Unit creations, in command order.
std::vector<const tactical::ScriptCreateObjectPayload*> reinforcement_creations(std::span<const tactical::PlayerCommand> commands) {
    std::vector<const tactical::ScriptCreateObjectPayload*> out;
    for (const auto& command : commands)
        if (const auto* created = std::get_if<tactical::ScriptCreateObjectPayload>(&command.payload);
            created != nullptr && (created->reinforcement & tactical::script_creation_reinforcement) != 0) out.push_back(created);
    return out;
}
// TL-20: saved reinforcement rows name the battle's first reinforcement creations, in command order, with their kept flags.
bool reinforcement_rows_match(std::span<const tactical::PlayerCommand> commands, std::span<const StoryReinforcementObject> rows) {
    const auto creations = reinforcement_creations(commands);
    if (rows.size() > creations.size()) return false;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].identity != creations[i]->identity
            || rows[i].kept != ((creations[i]->reinforcement & tactical::script_creation_kept) != 0)) return false;
    return true;
}
// TL-20: whether one of the units a story battle's creation made still stands (its references are live units only).
bool creation_standing(std::span<const std::pair<std::uint64_t, sim::EntityId>> references, std::uint64_t identity) {
    const auto first = std::lower_bound(references.begin(), references.end(), std::pair<std::uint64_t, sim::EntityId>{identity, 0});
    return first != references.end() && first->first < identity + tactical::script_reference_member_limit;
}
core::Result<tactical::PlayerCommand> decode_order(const galactic::TacticalLayerCommand& input,
    const tactical::TacticalSetup& setup, const sim::CommandKey key, const sim::SeatId seat) {
    auto decoded = tactical::decode_command_body(input.body, setup, key.player_id);
    if (!decoded) return decoded;
    auto command = std::move(decoded).value();
    // Human nested bytes cannot select an engine origin or another controller.
    if (tactical::command_body_opcode(command) != input.opcode
        || command.origin == tactical::CommandOrigin::engine
        || (command.issuing_seat.value != 0 && command.issuing_seat != seat))
        return fail<tactical::PlayerCommand>("invalid tactical opcode or forged controller provenance");
    command.key = key;
    if (setup.controllers) {
        command.issuing_seat = seat;
        command.origin = tactical::CommandOrigin::seat;
    } else if (command.origin != tactical::CommandOrigin::ordinary)
        return fail<tactical::PlayerCommand>("controller provenance requires an enabled policy");
    if (auto valid = tactical::validate_command_provenance(command, setup); !valid)
        return core::Result<tactical::PlayerCommand>::failure(valid.error());
    return core::Result<tactical::PlayerCommand>::success(std::move(command));
}
// #9969: a console (debug) command's refusal says so and names its seat, so the issuing viewer shows it in its console (every peer
// computes the same text from the agreed state). The seat's own command is matched by the "(seat N)" part.
core::Diagnostic console_refusal(core::Diagnostic diagnostic, const galactic::SeatId seat) {
    diagnostic.message = tactical::console_refusal_prefix(seat.value) + diagnostic.message;
    return diagnostic;
}
// #9969: a debug command of a battle whose agreed setup permits them is not an engine-only route a human seat forged: the
// payload allow-list and the permission are checked by decode_order (shape and provenance), the seat's own key by the caller.
bool human_battle_route(const tactical::PlayerCommand& command, const tactical::TacticalSetup& setup,
    const tactical::CampaignReserveAdmission& reserve) {
    if (command.debug) return setup.debug_permitted && tactical::debug_allowed_payload(command.payload);
    return tactical::human_wire_payload(command.payload, reserve);
}
// #9668: the objects an auto-resolve outcome destroyed that the admitted conflict does not list as forces. Admission lists a
// transport's or whole squadron's own object, never its passengers, so a named hero riding inside a lost carrier is one of these.
// Found from the live galaxy (fleets, surface forces, their nested contents), ascending id; `root` is the listed top-level object.
struct UnlistedCasualty { sim::EntityId id{}, root{}, parent{}; galactic::TypeId type{}; galactic::PlayerId owner{}; };
std::vector<UnlistedCasualty> unlisted_casualties(const galactic::GalacticSnapshot& snapshot, const std::span<const sim::EntityId> dead,
    const std::span<const ConflictForce> listed) {
    std::set<sim::EntityId> wanted;
    for (const auto id : dead)
        if (std::none_of(listed.begin(), listed.end(), [&](const auto& force) { return force.id == id; })) wanted.insert(id);
    std::vector<UnlistedCasualty> out;
    if (wanted.empty() || !snapshot.movement()) return out;
    const auto& contents = snapshot.movement()->contents;
    std::set<sim::EntityId> seen;
    const auto visit = [&](const galactic::FleetMember root, const galactic::PlayerId owner, const sim::EntityId parent) {
        std::vector<std::pair<galactic::FleetMember, sim::EntityId>> pending{{root, parent}};
        while (!pending.empty() && seen.size() <= galactic::galactic_max_objects) {
            const auto [member, holder] = pending.back(); pending.pop_back();
            if (!seen.insert(member.id).second) continue;
            if (member.id != root.id && wanted.contains(member.id)) out.push_back({member.id, root.id, holder, member.type, owner});
            const auto at = std::find_if(contents.begin(), contents.end(), [&](const auto& row) { return row.container == member.id; });
            if (at != contents.end()) for (const auto& child : at->children) pending.emplace_back(child, member.id);
        }
    };
    for (const auto& fleet : snapshot.fleets()) for (const auto& member : fleet.members) visit(member, fleet.owner, fleet.id);
    if (snapshot.control()) for (const auto& planet : snapshot.control()->planets) for (const auto& force : planet.landed)
        visit({force.id, force.type}, force.owner, planet.planet);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return out;
}
template <class A, class T> void checkpoint_game_owner(A& a, T& v) {
    a(v.tick, v.pending, v.last, v.executed, v.ended, v.last_battle,
        v.conflict_services, v.admission, v.queued_admissions, v.waiting_admissions,
        v.admissions, v.replay_admissions, v.votes, v.multiplayer_vote_timeout, v.vote_started, v.withdrawing_player, v.conflict_pause,
        v.conflicts, v.load_fixups, v.replay_fixups, v.replay_conflicts, v.replay_selected, v.history,
        v.timelines->galaxy, v.timelines->child, v.timelines->historical,
        v.interactive_seat.value, v.summary_conflict, v.story_call_sequence, v.network_producer_sequences, v.network_resume_state,
        v.pending_story_battle, v.pending_battle_end, v.pending_land_mission); // owner format 8: WST-50/114/123
}
} // namespace

void GameSession::Impl::derive_controllers(ConflictRecord& record) const {
    // ADR-020: final campaign entries derive control from the authoritative roster,
    // never a lobby option or a provider's preselected policy. Ordinary tactical
    // setups without campaign metadata keep their faction command model.
    if (record.tactical.campaign) {
        const auto& seats = world().seats();
        // D11/D12: a human seat of another faction joins a side before the battle starts. Until it chooses, the roster
        // counts it on the player team (the side it joins by default), so the policy is valid and the split enabled; the
        // effective mapping replaces the provisional rows once the join is resolved (refresh_battle_seats).
        const auto uninvolved = [&](const auto& seat) {
            return world().seat_control() && seat.active && seat.kind == sim::SeatKind::human
                && seat.player != record.invader && seat.player != record.defender;
        };
        const auto team = galactic::battle_player_team(seats, record.invader, record.defender);
        const auto humans = [&](const auto player) {
            return std::count_if(seats.begin(), seats.end(), [&](const auto& seat) {
                return (seat.player == player && seat.active && seat.kind == sim::SeatKind::human) || (player == team && uninvolved(seat));
            });
        };
        record.tactical.controllers.reset();
        // D12 (#8182 note): the joiners count when deciding whether the policy is enabled; the split itself is
        // redone once their join is resolved.
        // #10601: one human on each side needs it too, so that a player who drops has a standby AI to hand the side to
        // (only a session with seat control has drops).
        const auto invaders = humans(record.invader), defenders = humans(record.defender);
        if (invaders >= 2 || defenders >= 2 || (world().seat_control() && invaders && defenders)) {
            tactical::BattleControllerPolicy policy;
            for (const auto& player : record.tactical.players) {
                if (player.player_id != record.invader && player.player_id != record.defender) continue;
                // A lobby seats AI only for unheld factions, so a held faction gets a battle-only AI binding: it takes the side
                // over when the last human drops, during the battle (#10600) or before it (#10368).
                const bool seated_ai = std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
                    return seat.player == player.player_id && seat.kind == sim::SeatKind::ai;
                });
                const bool held = std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
                    return seat.player == player.player_id && seat.kind == sim::SeatKind::human;
                });
                const auto& controllers = world().seat_control();
                const bool passive = controllers && std::any_of(controllers->control.controllers.begin(),
                    controllers->control.controllers.end(), [&](const auto& row) {
                        return row.player == player.player_id && row.dropout == galactic::FactionControl::passive;
                    });
                const bool fallback = held && !seated_ai && !passive;
                const bool manned = humans(player.player_id) > 0;
                // Listed without any seat to command it, a faction refused the battle.
                if (!manned && !fallback && std::none_of(seats.begin(), seats.end(), [&](const auto& seat) {
                        return seat.player == player.player_id && seat.active && seat.kind == sim::SeatKind::ai;
                    })) continue;
                policy.factions.push_back({player.player_id, manned
                    ? tactical::FactionController::humans : tactical::FactionController::ai});
                if (fallback) policy.seats.push_back({battle_fallback_seat(player.player_id), player.player_id, sim::SeatKind::ai, !manned});
            }
            for (const auto& seat : seats) {
                const bool listed = std::any_of(policy.factions.begin(), policy.factions.end(),
                    [&](const auto& faction) { return faction.player == seat.player; });
                if (listed && (seat.player == record.invader || seat.player == record.defender)
                    && (seat.kind == sim::SeatKind::human || seat.kind == sim::SeatKind::ai))
                    policy.seats.push_back({seat.seat_id, seat.player, seat.kind, seat.active});
                else if (uninvolved(seat)) policy.seats.push_back({seat.seat_id, team, seat.kind, true});
            }
            std::sort(policy.factions.begin(), policy.factions.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
            std::sort(policy.seats.begin(), policy.seats.end(), [](const auto& a, const auto& b) { return a.seat < b.seat; });
            record.tactical.controllers = std::move(policy);
        }
        // Ignore supplied opt-in assignments as well as the flag itself. Retain
        // explicit structure classification only when the derived policy is on.
        for (auto& unit : record.tactical.units) {
            unit.controller_seat = {};
            if (!record.tactical.controllers || unit.control != tactical::UnitControl::shared_structure)
                unit.control = tactical::UnitControl::none;
        }
    }
}

core::Result<void> GameSession::stage_battle(ConflictRecord record, const tactical::TacticalContent& content,
    ScriptRequirement requirement) {
    std::optional<gc_profile::Scope> scripts_phase; // #9640: diagnostic counters only
    scripts_phase.emplace(gc_profile::Phase::be_stage_scripts);
    // WST-35: a starting space battle is told to the plots; the tactical plots they name load with it. An auto-resolved
    // battle starts no tactical mode and raises nothing.
    const bool idle = impl_->story_engine && !impl_->child && !impl_->staged;
    if (idle) {
        impl_->story_engine->clear_battle_plots();
        // WST-43: a battle that loads, in space or on land, starts with no retreat blocked. What the plots block on hearing
        // it start, below, holds in it.
        impl_->story_engine->clear_retreat_blocks();
        // WST-50: multiplayer tactical battles load no story.
        if (record.layer == BattleLayer::space && !record.corruption_mission && !impl_->world().multiplayer()) {
            galactic::story::TacticalNotice started;
            started.kind = galactic::story::Tactical::space_started;
            const auto name = impl_->story_planets.find(record.planet);
            if (name != impl_->story_planets.end()) started.planet = name->second;
            if (auto told = impl_->story_notice({std::nullopt, std::move(started), 0, 0, record.planet}); !told) return told;
            if (!impl_->story_engine->state().battle_plots.empty() && !record.tactical.story) {
                record.tactical.story = tactical::StoryBattleSetup{};
                // TL-24: this plot attached after entry. Fresh content still has the full starting rows.
                // Playback content only carries the recorded rows, including an older empty table.
                if (auto& campaign = record.tactical.campaign; campaign && campaign->relations.empty())
                    campaign->relations = content.combat.campaign_relations;
            }
        }
    }
    // #10600: the scripts prepare the battle AI from the record's controller policy, as a restore does, so it is derived first.
    auto prepared = record;
    impl_->derive_controllers(prepared);
    auto scripts = impl_->scripts_for(prepared, requirement);
    scripts_phase.reset();
    // A battle that does not stage leaves no plot list behind.
    if (!scripts) {
        if (idle) impl_->story_engine->clear_battle_plots();
        return core::Result<void>::failure(scripts.error());
    }
    auto staged = stage_battle(std::move(record), content, std::move(scripts).value());
    if (!staged && idle) impl_->story_engine->clear_battle_plots();
    return staged;
}
core::Result<void> GameSession::stage_battle(ConflictRecord record, const tactical::TacticalContent& content,
    authoritative::ScriptScheduler scripts) {
    const gc_profile::Scope stage_scope(gc_profile::Phase::be_stage);
    // WST-41: the battle takes the named-ability locks the campaign's plots have set by now.
    if (impl_->story_engine && record.tactical.campaign) {
        auto& locks = record.tactical.campaign->ability_locks;
        locks.clear();
        for (const auto& row : impl_->story_engine->state().ability_locks)
            locks.push_back({row.player, battle::type_id(row.type), row.ability, row.locked});
        // WST-43: only the battle's own players; a faction outside it has no retreat here, and a save could not name it.
        auto& blocked = record.tactical.campaign->retreat_blocked;
        blocked = impl_->story_engine->state().retreat_blocked;
        std::erase_if(blocked, [&](const auto player) {
            return std::none_of(record.tactical.players.begin(), record.tactical.players.end(),
                [&](const auto& row) { return row.player_id == player; });
        });
        // WST-43: the reinforcement blocks the plots left, of the battle's own players, in every battle. WST-42: a space battle
        // keeps the fog switch as the last plot left it; a land battle starts with the fog on.
        auto& grounded = record.tactical.campaign->reinforcement_blocked;
        grounded.clear();
        for (const auto& row : record.tactical.players)
            if (impl_->story_engine->reinforcement_blocked(row.player_id)) grounded.push_back(row.player_id);
        std::sort(grounded.begin(), grounded.end());
        record.tactical.campaign->fog_off = record.layer == BattleLayer::space
            && impl_->story_engine->state().fog_off.value_or(false);
    }
    if (auto allowed = impl_->tactical_selection(record, true, true); !allowed)
        return core::Result<void>::failure(allowed.error());
    if (impl_->failure || impl_->child || impl_->staged || record.id == 0 || impl_->ended.contains(record.id))
        return fail<void>("a conflict needs a fresh ID and an idle, healthy game session");
    if (record.forces.size() > galactic::galactic_max_objects || record.seats.size() > galactic::galactic_max_seats)
        return fail<void>("conflict record exceeds the session resource limits", galactic::diagnostic_codes::resource_limit);
    const auto snapshot = impl_->world().snapshot();
    if (record.invader == record.defender || record.invader == 0 || record.defender == 0
        || std::none_of(snapshot->planets().begin(), snapshot->planets().end(), [&](const auto& p) { return p.id == record.planet; }))
        return fail<void>("conflict needs two different owners and an existing planet");
    const bool reserved_admission = impl_->admission && impl_->admission->conflict.id == record.id;
    if (reserved_admission && record.tactical.first_free_entity_id)
        record.tactical.first_free_entity_id = std::max(*record.tactical.first_free_entity_id, impl_->world().next_entity_id());
    // #9283: a multiplayer galaxy keeps a block of identities for the orders of seats that stay out of this battle; the child
    // allocates above it. A story battle keeps one for the galactic objects its reinforcements make while it runs (TL-20).
    // max() with the unshifted bound keeps a recorded (already shifted) conflict unchanged on replay.
    if ((impl_->world().multiplayer() || record.tactical.story) && record.tactical.first_free_entity_id
        && impl_->world().next_entity_id() <= std::numeric_limits<sim::EntityId>::max() - galactic::galactic_stayout_entity_block)
        record.tactical.first_free_entity_id = std::max(*record.tactical.first_free_entity_id,
            impl_->world().next_entity_id() + galactic::galactic_stayout_entity_block);
    const auto first = record.tactical.first_free_entity_id;
    if (!first || *first <= record.id || impl_->world().next_entity_id() == sim::invalid_entity_id
        || (!reserved_admission && record.id < impl_->world().next_entity_id()))
        return fail<void>("conflict setup must reserve its ID and the shared allocator boundary");
    record.tactical.seed = child_seed(impl_->world().setup().seed, record.id);
    // DC-4 #8372: a battle inside a campaign permits debug commands exactly when the galaxy's agreed setup does.
    record.tactical.space_fleet_grouping = record.layer == BattleLayer::space && impl_->world().setup().space_fleet_grouping;
    record.tactical.debug_permitted = galactic::debug_console_permitted(impl_->world().setup());
    impl_->derive_controllers(record);
    if (auto split = prepare_battle_controllers(record.tactical, content); !split) return split;
    if (auto valid = tactical::validate_setup(record.tactical); !valid) return valid;
    if (content.retreat) tactical::resolve_cinematic_seats(record.tactical, content.economy.players);
    for (const auto owner : {record.invader, record.defender}) {
        if (std::none_of(snapshot->players().begin(), snapshot->players().end(), [owner](const auto& p) { return p.player_id == owner; })
            || std::none_of(record.tactical.players.begin(), record.tactical.players.end(), [owner](const auto& p) { return p.player_id == owner && p.commandable(); }))
            return fail<void>("both conflict owners must be known commandable tactical players");
    }
    sim::EntityId previous{};
    for (const auto& force : record.forces) {
        if (force.id <= previous || force.id >= *first || force.id == record.id || force.type == 0
            || static_cast<unsigned>(force.role) > static_cast<unsigned>(ForceRole::orbital)
            || (force.owner != record.invader && force.owner != record.defender && (force.role != ForceRole::orbital
                || std::none_of(snapshot->players().begin(), snapshot->players().end(), [&](const auto& p) { return p.player_id == force.owner; }))))
            return fail<void>("persistent force IDs and owners are invalid");
        previous = force.id;
        if (force.role == ForceRole::orbital) {
            bool matched{};
            if (snapshot->production()) for (const auto& planet : snapshot->production()->planets)
                if (planet.planet == record.planet) for (const auto& object : planet.objects)
                    if (object.id == force.parent) matched = true;
            if (!matched || !force.parent || force.destroy_after_tactical)
                return fail<void>("orbital copy must retain its live source structure");
        } else if (force.role != ForceRole::escort) {
            const auto fleet = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& f) { return f.id == force.parent && f.owner == force.owner; });
            std::vector<galactic::FleetMember> members;
            if (fleet != snapshot->fleets().end()) members = fleet->members;
            std::set<sim::EntityId> visited;
            bool matched = false;
            while (!members.empty() && visited.size() <= galactic::galactic_max_objects) {
                const auto member = members.back(); members.pop_back();
                if (!visited.insert(member.id).second) continue;
                if (member.id == force.id && member.type == force.type) { matched = true; break; }
                if (const auto* movement = snapshot->movement()) {
                    const auto contents = std::find_if(movement->contents.begin(), movement->contents.end(),
                        [&](const auto& row) { return row.container == member.id; });
                    if (contents != movement->contents.end())
                        members.insert(members.end(), contents->children.begin(), contents->children.end());
                }
            }
            if (!matched)
                return fail<void>("persistent forces must match their galactic parent and owner");
        }
        const auto unit = std::lower_bound(record.tactical.units.begin(), record.tactical.units.end(), force.id,
            [](const auto& row, const auto id) { return row.entity_id < id; });
        const bool deployed = unit != record.tactical.units.end() && unit->entity_id == force.id;
        if ((!deployed && force.role != ForceRole::reinforcement && force.role != ForceRole::retained && force.role != ForceRole::rider)
            || (deployed && (unit->type_id != (force.tactical_type ? force.tactical_type : force.type) || unit->owner != force.owner))
            || (deployed && force.purchase_type && tactical::purchase_identity(*unit) != force.purchase_type)
            || (force.role == ForceRole::rider && !tactical_force_alive(force, record.tactical.units)))
            return fail<void>("deployed persistent force must retain its ID, type and owner");
    }
    galactic::SeatId previous_seat{};
    for (const auto& binding : record.seats) {
        const auto* issuer = impl_->seat(binding.seat);
        if (binding.seat <= previous_seat || issuer == nullptr || !issuer->active
            || (binding.player != 0 && (binding.player != issuer->player
                || std::none_of(record.tactical.players.begin(), record.tactical.players.end(), [&](const auto& p) { return p.player_id == binding.player && p.commandable(); }))))
            return fail<void>("battle seats must be active, ordered and retain their owner; temporary roles await participation policy");
        previous_seat = binding.seat;
    }
    std::optional<gc_profile::Scope> create_phase;
    create_phase.emplace(gc_profile::Phase::be_stage_create);
    auto world = tactical::TacticalSession::create(record.tactical, content);
    if (!world) return core::Result<void>::failure(world.error());
    create_phase.emplace(gc_profile::Phase::be_stage_scripted);
    auto child = authoritative::ScriptedTacticalSession::create(std::move(world).value(), std::move(scripts));
    if (!child) return core::Result<void>::failure(child.error());
    create_phase.emplace(gc_profile::Phase::be_stage_hash);
    child.value().set_state_hasher(impl_->hasher);
    if (impl_->services(record).configure) {
        if (auto configured = impl_->services(record).configure(child.value()); !configured) return configured;
    }
    child.value().set_authoritative_hash(true);
    auto script_hash = child.value().script_state_hash();
    if (!script_hash) return core::Result<void>::failure(script_hash.error());
    const auto world_hash = sim::StateHash(child.value().world().state_sha256());
    auto record_hash = conflict_hash(record);
    if (!record_hash) return core::Result<void>::failure(record_hash.error());
    create_phase.reset();
    child.value().set_shared_mode_service([owner = impl_.get()] { return owner->update_child_timeline(); });
    if (impl_->story_engine && record.layer == BattleLayer::land) impl_->story_engine->turn_fog_on(); // WST-42
    impl_->staged.emplace(Impl::Child{.conflict = std::move(record), .session = std::move(child).value(),
        .sequences = {}, .killers = {}, .galaxy_hash = {}, .script_hash = std::move(script_hash).value(),
        .conflict_hash = std::move(record_hash).value(), .world_hash = world_hash, .controller_inputs = {},
        .reported_script_faults = {}, .story_reinforcements = {}, .reinforcement_scan = 0, .reinforcements_seen = 0});
    return core::Result<void>::success();
}
core::Result<void> GameSession::queue_conflict(ConflictRecord record, Arbitration arbitration) { return impl_->queue_conflict(std::move(record), arbitration); }
core::Result<void> GameSession::Impl::queue_conflict(ConflictRecord record, Arbitration arbitration) {
    auto& impl = *this;
    if (impl.failure || impl.child || impl.staged || impl.queued_admissions.size() + impl.waiting_admissions.size() >= galactic::galactic_max_objects
        || (!impl.services(record).content && impl.services(record).tactical_refusal.empty()) || !impl.conflict_services
        || !record.id || impl.ended.contains(record.id)
        || record.id < impl.world().next_entity_id() || !record.tactical.first_free_entity_id
        || *record.tactical.first_free_entity_id <= record.id || record.invader == record.defender
        || !record.invader || !record.defender
        || static_cast<std::uint8_t>(arbitration.route) > static_cast<std::uint8_t>(ConflictRoute::tactical)
            || static_cast<std::uint8_t>(arbitration.overrun) > static_cast<std::uint8_t>(OverrunLoser::invader))
        return fail<void>("conflict admission needs a fresh identity, pinned content and an idle service");
    // #4546: a land request needs a registered land provider or an auto-resolver to settle it; otherwise it would stay
    // pending for ever (headless or test sessions that never ran install_live). Refuse by name at admission.
    if (record.layer == BattleLayer::land && !impl.layer(BattleLayer::land).installed
        && !impl.services(record).content && !impl.auto_resolver)
        return fail<void>("land tactical provider is unavailable: no land provider or auto-resolver is registered",
            unavailable_conflict_tactical);
    // The host's live request is the only way a result can settle; a flagged conflict without one would fail at its result.
    if (record.corruption_mission != (record.corruption_request != 0))
        return fail<void>("corruption mission conflicts carry exactly their live host request");
    if (auto valid = tactical::validate_setup(record.tactical); !valid) return valid;
    const auto snapshot = impl.world().snapshot();
    if (std::none_of(snapshot->planets().begin(), snapshot->planets().end(), [&](const auto& p) { return p.id == record.planet; }))
        return fail<void>("conflict planet is absent");
    for (const auto owner : {record.invader, record.defender})
        if (std::none_of(snapshot->players().begin(), snapshot->players().end(), [&](const auto& p) { return p.player_id == owner; }))
            return fail<void>("conflict owner is absent");
    sim::EntityId previous{};
    for (const auto& force : record.forces) {
        if (force.id <= previous || force.id >= *record.tactical.first_free_entity_id || force.id == record.id || !force.type
            || static_cast<unsigned>(force.role) > static_cast<unsigned>(ForceRole::orbital)
            || (force.owner != record.invader && force.owner != record.defender && (force.role != ForceRole::orbital
                || std::none_of(snapshot->players().begin(), snapshot->players().end(), [&](const auto& p) { return p.player_id == force.owner; }))))
            return fail<void>("invalid admitted force identities");
        previous = force.id;
    }
    if ((impl.admission && impl.admission->conflict.id == record.id)
        || (!impl.queued_admissions.empty() && record.id < *impl.queued_admissions.back().conflict.tactical.first_free_entity_id)
        || std::any_of(impl.queued_admissions.begin(), impl.queued_admissions.end(), [&](const auto& e) { return e.conflict.id == record.id; })
        || std::any_of(impl.waiting_admissions.begin(), impl.waiting_admissions.end(), [&](const auto& e) { return e.conflict.id == record.id; }))
        return fail<void>("duplicate admitted conflict identity");
    impl.settle_land_route(record, arbitration);
    impl.queued_admissions.push_back(RecordedAdmission{impl.tick, std::move(record), arbitration});
    return core::Result<void>::success();
}
namespace {
// #9636: an admitted force is frozen when the conflict is admitted, but an object script (Object.Despawn), a sale or a
// destruction can remove the object while the battle prompt is still open, and a fleet can leave the planet. The same
// parent/member match that staging requires, as a test, plus the orbit the live gather (WAR-13/14) reads: a force that is
// not at the conflict planet takes no part, whether it left the galaxy (`gone`) or is alive somewhere else (`elsewhere`).
// Such a force is dropped before the battle is built, the way a dead object leaves a retail battle, instead of refusing the
// whole conflict. Begin and the auto-resolver agree: a fleet that merely moved away is absent from this conflict, never
// "despawned".
enum class ForcePresence { here, elsewhere, gone };
ForcePresence force_presence(const ConflictForce& force, const ConflictRecord& record, const galactic::GalacticSnapshot& snapshot) {
    if (force.id == record.station) return ForcePresence::here;
    if (force.role == ForceRole::orbital) {
        if (!force.parent || !snapshot.production()) return ForcePresence::here; // no production section: nothing to test against
        for (const auto& planet : snapshot.production()->planets)
            if (planet.planet == record.planet) for (const auto& object : planet.objects)
                if (object.id == force.parent) return ForcePresence::here;
        return ForcePresence::gone;
    }
    if (force.role == ForceRole::escort) return ForcePresence::here; // no galactic identity of its own
    if (record.layer == BattleLayer::land && force.parent == record.planet) {
        // A landed ground unit hangs from the planet's surface list, not from a fleet.
        const auto* control = snapshot.control();
        if (!control) return ForcePresence::here; // no control section: nothing to test against
        for (const auto& surface : control->planets)
            if (surface.planet == record.planet) for (const auto& landed : surface.landed)
                if (landed.id == force.id && landed.type == force.type && landed.owner == force.owner) return ForcePresence::here;
        return ForcePresence::gone;
    }
    const auto fleet = std::find_if(snapshot.fleets().begin(), snapshot.fleets().end(),
        [&](const auto& f) { return f.id == force.parent && f.owner == force.owner; });
    std::vector<galactic::FleetMember> members;
    if (fleet != snapshot.fleets().end()) members = fleet->members;
    std::set<sim::EntityId> visited;
    while (!members.empty() && visited.size() <= galactic::galactic_max_objects) {
        const auto member = members.back(); members.pop_back();
        if (!visited.insert(member.id).second) continue;
        if (member.id == force.id && member.type == force.type)
            return fleet->orbit == record.planet ? ForcePresence::here : ForcePresence::elsewhere;
        if (const auto* movement = snapshot.movement()) {
            const auto contents = std::find_if(movement->contents.begin(), movement->contents.end(),
                [&](const auto& row) { return row.container == member.id; });
            if (contents != movement->contents.end())
                members.insert(members.end(), contents->children.begin(), contents->children.end());
        }
    }
    return ForcePresence::gone;
}
// `elsewhere_only`: drop only the forces that are alive at another place (the auto-resolver reports a force that left the
// galaxy itself, as FIX A made it).
std::size_t prune_absent_forces(ConflictRecord& record, const galactic::GalacticSnapshot& snapshot, const bool elsewhere_only = false) {
    return std::erase_if(record.forces, [&](const auto& force) {
        const auto presence = force_presence(force, record, snapshot);
        return elsewhere_only ? presence == ForcePresence::elsewhere : presence != ForcePresence::here;
    });
}
// WGM-60: whether the conquest may land this force of the invader. The conquest itself takes no more than the ground holds.
bool landing_transport(const ConflictRecord& record, const ConflictForce& force, const ForceDisposition disposition,
    const galactic::GalacticSetup& setup) {
    return force.owner == record.invader && disposition == ForceDisposition::survived && setup.fleet_control
        && std::any_of(setup.fleet_control->types.begin(), setup.fleet_control->types.end(),
            [&](const auto& row) { return row.type == force.type && row.transport; });
}
// WGM-60: the force manifest (and hence its survivors) is sorted by ID. Only the matching
// invasion gives us the selection and order to use when the surface runs out of places.
void order_invasion_survivors(galactic::ControlBattleReturn& returned, const galactic::GalacticSession& world,
    const sim::EntityId conflict) {
    const auto* invasion = world.pending_native_invasion();
    if (!invasion || invasion->state != galactic::NativeInvasion::State::conflict || invasion->conflict != conflict) return;

    auto& survivors = returned.surviving_invaders;
    std::vector<galactic::SurfaceForce> landing;
    for (const auto& transport : invasion->transports) {
        const auto live = std::lower_bound(survivors.begin(), survivors.end(), transport.id,
            [](const auto& force, const auto id) { return force.id < id; });
        if (live != survivors.end() && live->id == transport.id) landing.push_back(*live);
    }
    survivors = std::move(landing);
}
// Whether the force stands on the planet's ground or in a fleet of its owner in the planet's orbit, not inside another unit.
bool landed_or_in_orbit(const ConflictForce& force, const ConflictRecord& record, const galactic::GalacticSnapshot& snapshot) {
    if (const auto* control = snapshot.control()) for (const auto& row : control->planets)
        if (row.planet == record.planet && std::find(row.landed.begin(), row.landed.end(),
            galactic::SurfaceForce{force.id, force.type, force.owner}) != row.landed.end()) return true;
    return std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
        return fleet.owner == force.owner && fleet.orbit == record.planet && !fleet.motion.transit
            && std::any_of(fleet.members.begin(), fleet.members.end(),
                [&](const auto& member) { return member.id == force.id && member.type == force.type; });
    });
}
// #14112: a landing of single companies takes them out of their fleets into one of their own, in the step that asks for the
// conflict. The conflict remembers the fleet each one came from, for a called off attack.
void remember_landing_fleets(ConflictRecord& record, const galactic::GalacticEvent& request, const galactic::GalacticSnapshot& snapshot) {
    for (auto& force : record.forces) {
        if (force.owner != record.invader || force.parent != request.subject || force.carrier) continue;
        for (const auto& event : snapshot.events()) {
            if (event.kind != galactic::GalacticEventKind::member_detached || event.producer != request.producer
                || event.sequence != request.sequence || event.subject != force.id || event.value == force.parent) continue;
            if (std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
                    return fleet.id == event.value && fleet.owner == force.owner && fleet.orbit == record.planet; }))
                force.carrier = event.value;
            break;
        }
    }
}
std::size_t prune_vanished_forces(ConflictRecord& record, const galactic::GalacticSnapshot& snapshot) {
    return prune_absent_forces(record, snapshot);
}
// #9636 follow-up (round 3): the live manifest of the gather that let the battle begin adds the forces the frozen admission
// lacks (a replacement or arriving force); an admitted force that is still here keeps its own record. Ascending ID, as staging
// requires. Only the two sides' forces enter.
void adopt_live_forces(ConflictRecord& record, std::vector<ConflictForce> live) {
    for (auto& force : live) {
        if (force.owner != record.invader && force.owner != record.defender) continue;
        if (std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& row) { return row.id == force.id; })) continue;
        record.forces.push_back(std::move(force));
    }
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
}
// The live fleet that stands in for the arrival when the conflict is arbitrated again: the invader's first orbit fleet at the
// planet (the order the live gather lists them in), none when the invader has nothing left there.
std::optional<sim::EntityId> live_arrival_fleet(const ConflictRecord& record, const galactic::GalacticSnapshot& snapshot) {
    const galactic::Fleet* best = nullptr;
    for (const auto& fleet : snapshot.fleets()) {
        if (fleet.orbit != record.planet || fleet.owner != record.invader) continue;
        if (!best || std::pair(fleet.motion.orbit_entry, fleet.id) < std::pair(best->motion.orbit_entry, best->id)) best = &fleet;
    }
    return best ? std::optional<sim::EntityId>(best->id) : std::nullopt;
}
} // namespace
void prune_departed_forces(ConflictRecord& conflict, const galactic::GalacticSnapshot& snapshot) {
    prune_absent_forces(conflict, snapshot, true);
}
void refresh_battle_forces(ConflictRecord& conflict, const galactic::GalacticSnapshot& snapshot, std::vector<ConflictForce> live) {
    prune_vanished_forces(conflict, snapshot);
    adopt_live_forces(conflict, std::move(live));
}
core::Result<void> GameSession::select_pending_battle(bool fight, const sim::PartitionExecutor& executor, ForecastTicket ticket) {
    auto& impl = *impl_;
    if (!impl.admission) return fail<void>("no pending conflict");
    const auto& entry = *impl.admission;
    // #8171: in a multiplayer game a battle that cannot be entered (its provider refuses, its content cannot be built or
    // staged) never ends the match: the conflict settles through the shared auto-resolver on every peer. The branch is
    // decided only from the agreed session state and the entry's own result, which is computed from frozen preparation data
    // (the prepared identity is compared across peers); no filesystem, clock or local configuration enters it. A multiplayer
    // game is set up with its resolver (live start and restore refuse without it). The decision is saved state (the route
    // and the votes, below), so the route recompute keeps it; the per-conflict latch only covers a second call on the
    // decision tick. A recorded selection (replay or restore) is never re-decided: it already entered once.
    const auto latch = impl.entry_fallback.find(entry.conflict.id);
    const bool latched = latch != impl.entry_fallback.end();
    // The call that decided the fallback this tick already stepped the solver; the tail's second call must not step it again.
    if (latched && latch->second == impl.tick) return core::Result<void>::success();
    const bool may_fall_back = impl.world().multiplayer() && static_cast<bool>(impl.auto_resolver)
        && !impl.replay_selected.contains(entry.conflict.id);
    std::optional<core::Diagnostic> entry_refusal;
    // #9636 follow-up (WAR-18): use the resolver's live gather as the sole side-loss decision.
    // Frozen admission forces are pruned before entry, but cannot decide whether a replacement keeps a side alive.
    // The same gather lists the forces the battle is staged with (round 3 of the review): a replacement that keeps a side alive
    // must be in the battle, exactly as Auto fights it.
    bool arbitrate_again = false;
    std::vector<ConflictForce> live_forces;
    // A corruption mission battle is the choice's own map with its own units: no galactic force enters it (WGCH-126), so there is no
    // live set to gather and it is never a side-loss. A story battle (WST-50) is the same: its sides are what the mission map places,
    // so a side without a human has no galactic combatant, and it begins as the story launched it.
    if (!latched && fight && !entry.conflict.corruption_mission && entry.conflict.story_plot.empty()
        && !impl.replay_selected.contains(entry.conflict.id) && impl.conflict_viability) {
        const auto snapshot = impl.world().snapshot();
        auto viable = impl.conflict_viability(entry.conflict, *snapshot, executor);
        if (!viable) return core::Result<void>::failure(viable.error());
        arbitrate_again = !viable.value().contested;
        live_forces = std::move(viable.value().forces);
    }
    const auto return_to_arbitration = [&]() -> core::Result<void> {
        // WAR-18: initiation failed; the conflict service cleans up, closes the dialog and returns the conflict to arbitration.
        // Arbitration runs again over the live set: the same admission service that admitted it (WGM-42/103/105), fed the live
        // invader fleet at the planet; a land invasion that came from a native request is simply put back in the queue so the
        // normal tail admits it again, or lands it undefended (WGA-236). An AI's invasion whose faction a human took meanwhile
        // ends there instead (WGS-P10). Nothing here decides an outcome.
        const auto closed = entry.conflict; // `entry` is gone once the admission is reset
        const auto snapshot = impl.world().snapshot();
        std::string note = "the battle for conflict " + std::to_string(closed.id) + " lost a side before it began";
        const auto close = [&]() -> core::Result<void> {
            impl.entry_notes.push_back(note);
            impl.entry_fallback.erase(closed.id);
            impl.pinned_rules.erase(closed.id);
            impl.ended.insert(closed.id);
            if (impl.conflict_pause) { auto resumed = impl.world().adjust_conflict_pause(false); if (!resumed) return resumed; }
            impl.conflict_pause = false;
            impl.admission.reset(); impl.zoom_released = 0; impl.votes.clear(); impl.vote_started.reset(); impl.withdrawing_player = 0;
            impl.refresh_system_hold();
            return core::Result<void>::success();
        };
        if (closed.layer == BattleLayer::land) {
            auto reopened = impl.world().reopen_native_invasion(closed.id);
            if (!reopened) return core::Result<void>::failure(reopened.error());
            if (reopened.value()) {
                note += "; the invasion is arbitrated again";
                return close(); // the native tail admits it again on the next tick; a taken faction's AI order has ended instead
            }
        }
        {
            const auto& admission = impl.layer(closed.layer).services.admission;
            const auto fleet = live_arrival_fleet(closed, *snapshot);
            if (admission && fleet) {
                const galactic::GalacticEvent event{snapshot->completed_tick(), closed.layer == BattleLayer::land
                    ? galactic::GalacticEventKind::land_conflict_requested : galactic::GalacticEventKind::movement_conflict,
                    {}, *fleet, 0, closed.planet};
                auto candidate = admission(*snapshot, event, closed.id);
                if (!candidate) return core::Result<void>::failure(candidate.error());
                // #14112: the fresh record knows nothing of the fleets the landing companies came from.
                if (candidate.value() && impl.land_prompt(closed)) for (auto& force : candidate.value()->conflict.forces) {
                    const auto old = std::find_if(closed.forces.begin(), closed.forces.end(), [&](const auto& row) { return row.id == force.id; });
                    if (old != closed.forces.end() && old->owner == force.owner && old->parent == force.parent) force.carrier = old->carrier;
                }
                if (candidate.value() && candidate.value()->conflict.id == closed.id && candidate.value()->conflict.layer == closed.layer
                    && candidate.value()->conflict.planet == closed.planet
                    && (candidate.value()->conflict.invader != closed.invader || candidate.value()->conflict.defender != closed.defender
                        || candidate.value()->conflict.forces != closed.forces)) {
                    // Two hostile sides stand at the planet now: the conflict stays pending with its live record and a fresh
                    // route; the frozen admission and the votes of the old record are dropped.
                    impl.settle_land_route(candidate.value()->conflict, candidate.value()->arbitration);
                    impl.admission->conflict = std::move(candidate.value()->conflict);
                    impl.admission->arbitration = candidate.value()->arbitration;
                    impl.entry_fallback.erase(closed.id); impl.votes.clear(); impl.vote_started.reset();
                    impl.entry_notes.push_back(note + "; it was arbitrated again over the forces now at the planet");
                    return core::Result<void>::success();
                }
            }
        }
        note += "; arbitration finds no two hostile sides at the planet and the conflict ends without a result";
        return close();
    };
    if (arbitrate_again) return return_to_arbitration();
    if (latched) fight = false;
    else {
        auto selection = impl.tactical_selection(entry.conflict, fight,
            entry.arbitration.forced_tactical || impl.replay_selected.contains(entry.conflict.id));
        if (!selection) {
            if (!may_fall_back) return core::Result<void>::failure(selection.error());
            entry_refusal = selection.error();
            fight = false;
        } else fight = selection.value();
    }
    if (fight) {
        const auto entered = [&]() -> core::Result<void> {
            auto conflict = entry.conflict;
            const auto selected = impl.replay_selected.find(conflict.id);
            const bool recorded_selection = selected != impl.replay_selected.end();
            if (recorded_selection) {
                if (selected->second.entry_tick != impl.tick) return fail<void>("recorded child selection tick differs");
                conflict = selected->second.conflict;
            }
            if (!recorded_selection) refresh_battle_forces(conflict, *impl.world().snapshot(), std::move(live_forces)); // #9636
            if (!recorded_selection) conflict.structure_markers = impl.return_state.structure_markers;
            if (!recorded_selection) {
                conflict.upgrades.clear();
                for (const auto& row : impl.return_state.upgrades) if (row.planet == conflict.planet) conflict.upgrades.push_back(row.upgrade);
            }
            auto prepared = [&]() -> core::Result<ResolvedConflictEntry> {
                const gc_profile::Scope entry_scope(gc_profile::Phase::be_entry_service); // #9640: diagnostic counters only
                if (!recorded_selection && !conflict.tactical.skirmish && impl.services(conflict).entry)
                    return impl.services(conflict).entry(conflict, *impl.world().snapshot(), impl.world().next_entity_id());
                if (!impl.services(conflict).content) return fail<ResolvedConflictEntry>("tactical content provider is unavailable");
                auto content = impl.services(conflict).content(conflict);
                if (!content) return core::Result<ResolvedConflictEntry>::failure(content.error());
                return core::Result<ResolvedConflictEntry>::success({conflict, std::move(content).value()});
            }();
            if (!prepared) return core::Result<void>::failure(prepared.error());
            conflict = std::move(prepared.value().conflict);
            if (conflict.id != entry.conflict.id || conflict.layer != entry.conflict.layer
                || conflict.planet != entry.conflict.planet || conflict.invader != entry.conflict.invader
                || conflict.defender != entry.conflict.defender || conflict.seats != entry.conflict.seats)
                return fail<void>("entry resolver changed the admitted conflict identity or seats");
            // AB-45: only a newly entered battle takes the preference; a recorded one already holds its own.
            if (!recorded_selection) for (auto& player : conflict.tactical.players) {
                if (std::find(impl.manual_ability_players.begin(), impl.manual_ability_players.end(), player.player_id)
                    != impl.manual_ability_players.end()) player.flags |= tactical::player_flag_manual_abilities;
            }
            auto staged = stage_battle(conflict, prepared.value().content);
            if (!staged) return staged;
            // Published only for an entry that staged: a failed staging must not leak notes into the next step.
            impl.entry_notes.insert(impl.entry_notes.end(), std::make_move_iterator(prepared.value().notes.begin()),
                std::make_move_iterator(prepared.value().notes.end()));
            impl.entry_infos.insert(impl.entry_infos.end(), std::make_move_iterator(prepared.value().info.begin()),
                std::make_move_iterator(prepared.value().info.end()));
            if (recorded_selection) impl.replay_selected.erase(selected);
            return core::Result<void>::success();
        }();
        if (!entered) {
            if (!may_fall_back) return entered;
            entry_refusal = entered.error();
            fight = false;
        }
    }
    if (entry_refusal) {
        impl.entry_fallback[entry.conflict.id] = impl.tick;
        // Saved state carries the decision: the auto-resolve route, and a human side's vote of Auto-Resolve, so the route
        // recompute in the conflict tail keeps it and a checkpoint taken during the solve saves and resumes the solver.
        impl.admission->arbitration.route = ConflictRoute::instant_auto;
        // Every side with a human-kind seat, active or not: a side that rejoins later must already carry the Auto-Resolve
        // vote, or the route recompute would turn the fallback back into a vote.
        for (const auto owner : {entry.conflict.invader, entry.conflict.defender}) {
            const auto& seats = impl.world().seats();
            if (std::any_of(seats.begin(), seats.end(), [&](const auto& seat) {
                    return seat.kind == galactic::SeatKind::human && seat.player == owner; }))
                impl.votes[owner] = false;
        }
        // Reported once per peer through the tick's diagnostics (a warning in the log and the session notices).
        impl.entry_notes.push_back("the battle for conflict " + std::to_string(entry.conflict.id) + " could not be entered ("
            + entry_refusal->code + ": " + entry_refusal->message + "); it is resolved automatically and the game continues");
    }
    if (!fight) {
        auto arbitration = entry.arbitration;
        arbitration.solver_rule = impl.auto_resolve_rule(entry.conflict.id);
        // A recording already carries the return. A bound resolver still runs its initiation
        // services, but must agree with the journal instead of appending the same battle twice.
        const auto pending = impl.world().pending_outcomes();
        const bool recorded = arbitration.solver_rule->solver == galactic::AutoResolveSolverId::modern
            && !pending.empty() && pending.front().conflict == entry.conflict.id;
        const bool due = recorded && pending.front().completed_tick == impl.tick + 1;
        if (!impl.auto_resolver && !due) return core::Result<void>::success();
        // #9324: initiation of a strategic auto-resolve runs the scoring module's tactical-statistics reset on the campaign's
        // registry (retail capture). Initiation is the solver's first call that does not wait out a dialog delay; the saved solver
        // state (the progress it publishes) says whether that already happened, so a checkpoint taken mid-solve never repeats it.
        const auto initiated_before = [&] {
            const auto progress = auto_resolve_progress();
            return progress && progress->initiated && progress->conflict == entry.conflict.id;
        }();
        // #9636 follow-up: a force that is alive but no longer at the planet is absent from this conflict, as in Begin. Dropped
        // from the saved conflict before the solve starts; a force that left the galaxy is reported by the solver itself.
        // Preserve the admitted prompt (including its public enemy count) on refusal.
        std::optional<ConflictRecord> candidate;
        if (ticket) candidate = entry.conflict;
        auto& conflict = candidate ? *candidate : impl.admission->conflict;
        if (!initiated_before && !impl.replay_selected.contains(entry.conflict.id))
            prune_absent_forces(conflict, *impl.world().snapshot(), true);
        arbitration.forecast = std::move(ticket);
        auto result = [&]() -> core::Result<std::optional<AutoResolveOutcomeApplication>> {
            if (impl.auto_resolver) return impl.auto_resolver(conflict, *impl.world().snapshot(), executor, arbitration);
            auto saved = decode_auto_resolve_outcome(pending.front().payload);
            if (!saved) return core::Result<std::optional<AutoResolveOutcomeApplication>>::failure(saved.error());
            return core::Result<std::optional<AutoResolveOutcomeApplication>>::success(std::move(saved).value());
        }();
        if (result && candidate) impl.admission->conflict = std::move(*candidate);
        if (result && result.value() && impl.auto_resolver && impl.world().multiplayer() && arbitration.solver_rule)
            impl.check_room_forecast(impl.admission->conflict, *arbitration.solver_rule, *result.value());
        if (!result) {
            // WAR-18: the resolver's initiate check found a side with no combatant; the conflict returns to arbitration.
            if (result.error().code == conflict_initiation_refused) return return_to_arbitration();
            return core::Result<void>::failure(result.error());
        }
        if ((impl.auto_resolve_reset || impl.has_scoring_script()) && !initiated_before) {
            const auto progress = auto_resolve_progress();
            if (result.value() || (progress && progress->initiated && progress->conflict == entry.conflict.id)) {
                if (impl.auto_resolve_reset) {
                    auto reset = impl.auto_resolve_reset();
                    if (!reset) return reset;
                }
                if (auto called = impl.call_scoring_reset(); !called) return called;
            }
        }
        if (!result.value() && due) return fail<void>("modern auto-resolve missed its recorded return tick");
        if (!result.value()) return core::Result<void>::success();
        for (auto& note : result.value()->solver_notes) impl.entry_notes.push_back(std::move(note));
        result.value()->solver_notes.clear();
        const auto& application = *result.value();
        const auto& resolved = application.result;
        if (application.planet != entry.conflict.planet || application.invader != entry.conflict.invader
            || application.defender != entry.conflict.defender || application.land != (entry.conflict.layer == BattleLayer::land)
            || resolved.conflict != entry.conflict.id
            || (resolved.winner != entry.conflict.invader && resolved.winner != entry.conflict.defender)
            || resolved.forces.size() != entry.conflict.forces.size()) return fail<void>("invalid auto-resolve outcome");
        for (std::size_t i = 0; i < resolved.forces.size(); ++i)
            if (resolved.forces[i].id != entry.conflict.forces[i].id) return fail<void>("auto-resolve force identities differ");
        // WAR-49..63: one journaled return, including control, losses and retreat.
        // Tactical return adapters use the same application services.
        if (recorded) {
            auto bytes = encode_auto_resolve_outcome(application);
            if (!bytes || !due || bytes.value() != pending.front().payload)
                return fail<void>("modern auto-resolve differs from its recorded return");
        } else {
            auto staged = stage_auto_resolve_outcome(application);
            if (!staged) return staged;
        }
        impl.pinned_rules.erase(entry.conflict.id);
        impl.ended.insert(entry.conflict.id);
        // The auto-resolver stays in the parent tail. GalacticSession seals this
        // logical tick once; it must not take the child's frontier-advance route.
        if (impl.conflict_pause) { auto resumed = impl.world().adjust_conflict_pause(false); if (!resumed) return resumed; }
        impl.conflict_pause = false;
    }
    impl.entry_fallback.erase(entry.conflict.id);
    impl.admission.reset(); impl.zoom_released = 0; impl.votes.clear(); impl.vote_started.reset(); impl.withdrawing_player = 0;
    impl.refresh_system_hold();
    return core::Result<void>::success();
}
core::Result<void> GameSession::submit(const galactic::GameCommand& command, ForecastTicket forecast) {
    // #10201: a paused-frame call-in runs between two ticks (service_paused_battle) and is recorded as it runs; it is never queued.
    if (const auto* input = std::get_if<galactic::TacticalLayerCommand>(&command.payload); input && input->paused)
        return fail<void>("a paused-frame call-in is serviced between ticks, not queued");
    if (auto admitted = admit_command(command); !admitted) return admitted;
    if (forecast && !impl_->world().multiplayer() && std::holds_alternative<galactic::BattleChoice>(command.payload))
        impl_->forecast_orders.emplace(command.key, std::move(forecast));
    auto& queued = impl_->pending.emplace(command.key, command).first->second;
    if (auto* change = std::get_if<galactic::SetAutoResolve>(&queued.payload);
        change && change->selection.solver == galactic::AutoResolveSolverId::modern
        && !impl_->world().multiplayer() && impl_->resolver_inputs)
        change->selection.fingerprint = auto_resolver_file_fingerprint(*impl_->resolver_inputs);
    impl_->last.insert_or_assign(command.key.seat, std::pair{command.key.tick, command.key.sequence});
    return core::Result<void>::success();
}
// What submit() checks before a command may queue: the session's own rules, from the agreed state.
core::Result<void> GameSession::admit_command(const galactic::GameCommand& command) const {
    if (std::holds_alternative<galactic::PostLoadFixup>(command.payload) || std::holds_alternative<galactic::SeatAdmit>(command.payload))
        return fail<void>("load fixups are internal restore commands");
    if (impl_->failure) return core::Result<void>::failure(*impl_->failure);
    const auto* issuer = impl_->seat(command.key.seat);
    // A new person who is lost again before the tick of the admission ran: the seat is admitted at the start of that tick and left in it.
    const auto admitted = [&] {
        const auto staged = impl_->replay_fixups.equal_range(command.key.tick);
        return std::any_of(staged.first, staged.second, [&](const auto& row) {
            return row.second.key.seat == command.key.seat && std::holds_alternative<galactic::SeatAdmit>(row.second.payload); });
    };
    if (issuer == nullptr && !(std::holds_alternative<galactic::SeatLeave>(command.payload) && admitted()))
        return fail<void>("unknown game-command seat", galactic::diagnostic_codes::unknown_issuer);
    if (command.key.tick < impl_->tick) return fail<void>("session tick already executed", galactic::diagnostic_codes::late_command);
    if (command.key.tick >= galactic::galactic_max_ticks || impl_->pending.size() + impl_->history.executed_dropped + impl_->executed.size() >= galactic::galactic_max_commands)
        return fail<void>("session command limit reached", galactic::diagnostic_codes::resource_limit);
    // #12483: with several humans each seat has its own share of that limit. The cursor a seat's sequence continues from is
    // saved, so a loaded campaign goes on counting. A departure or a return is the network's own command and always passes.
    if (issuer != nullptr && issuer->kind == galactic::SeatKind::human
        && command.key.sequence >= sim::seat_order_share(galactic::galactic_max_commands, sim::max_match_seats)
        && !std::holds_alternative<galactic::SeatLeave>(command.payload) && !std::holds_alternative<galactic::SeatRejoin>(command.payload)) {
        const auto seats = impl_->world().seats();
        if (std::count_if(seats.begin(), seats.end(), [](const auto& row) { return row.kind == galactic::SeatKind::human; }) > 1)
            return fail<void>("seat " + std::to_string(command.key.seat.value) + " has used its share of the session's commands",
                galactic::diagnostic_codes::resource_limit);
    }
    const std::pair order{command.key.tick, command.key.sequence};
    const auto old = impl_->last.find(command.key.seat);
    if (old != impl_->last.end() && !(old->second < order))
        return fail<void>("command does not follow this seat's previous submission", galactic::diagnostic_codes::command_order);
    // WGM-174/177, GCMP-04: a battle choice is admitted at execution from the agreed session state, never here
    // from a publication: the alert view carries the local seat, speech and wall-clock facts, which differ
    // between peers (process_session_commands).
    const auto layer = galactic::layer_of(command.payload);
    if (galactic::decode_payload(layer, galactic::opcode_of(command.payload), galactic::encode_payload(command.payload)) != std::optional(command.payload))
        return fail<void>("malformed game command");
    if (const auto* input = std::get_if<galactic::TacticalLayerCommand>(&command.payload)) {
        const auto player = impl_->player(command.key.seat);
        // #8864 (D11): while an uninvolved human seat is still choosing a side the child sits at tick zero and no seat has a battle
        // view; say that instead of the generic refusal below. Not hashed: a diagnostic only.
        if (impl_->child && impl_->role_pending() && impl_->child->conflict.id == input->conflict && player != 0 && issuer->active)
            return fail<void>("tactical order refused: the battle has not started, a player is still choosing a side");
        if (impl_->child && impl_->world().battle_ready_pending() && impl_->child->conflict.id == input->conflict && player != 0 && issuer->active)
            return fail<void>("tactical order refused: the battle has not started, a player's battle view is still loading");
        if (!impl_->child || impl_->role_pending() || impl_->child->conflict.id != input->conflict || player == 0 || !issuer->active)
            return fail<void>("no matching battle or this seat has no commandable battle side");
        const bool typed_console = input->opcode == tactical::command_opcode_debug;
        if (typed_console && !impl_->child->conflict.tactical.debug_permitted)
            return core::Result<void>::failure(console_refusal(fail<void>(std::string(tactical::console_cheats_off_text)).error(), command.key.seat));
        auto decoded = decode_order(*input, impl_->child->conflict.tactical, {0, player, 1}, command.key.seat);
        if (!decoded) return core::Result<void>::failure(typed_console ? console_refusal(decoded.error(), command.key.seat) : decoded.error());
        if ((impl_->world().seat_control() || impl_->world().multiplayer()) && issuer->kind == galactic::SeatKind::human
            && !human_battle_route(decoded.value(), impl_->child->conflict.tactical, impl_->reserve_admission(player)))
            return fail<void>("human battle seat cannot issue engine-only orders");
    } else if (const auto* console = std::get_if<galactic::DebugConsoleCommand>(&command.payload)) {
        if (const auto problem = galactic::debug_console_admission_problem(impl_->world().setup(), console->verb, console->version,
                console->args.size()); !problem.empty())
            return fail<void>(std::string(problem));
        if (!find_debug_verb_executor(console->verb)) return fail<void>("no executor for this debug verb");
    } else if ((std::holds_alternative<galactic::DebugSetPlanetOwner>(command.payload)
        || std::holds_alternative<galactic::DebugSetFleetOrbit>(command.payload)) && !impl_->world().setup().debug_commands)
        return fail<void>("debug commands are off in this session");
    return core::Result<void>::success();
}
// #10201 (TP-03a): a reinforcement call-in a solo player made while the battle is paused runs now, between two session ticks,
// in the child's paused frame (TacticalSession::reinforce_in_paused_frame). Success(false): nothing changed and the caller
// submits it as an ordinary command, which runs in the next tick. Success(true): it ran and is recorded like an executed
// command; a replay or a restore finds it in the recording and runs it again before the commands of the same tick
// (process_session_commands).
core::Result<bool> GameSession::run_paused_battle_command(const galactic::GameCommand& command) {
    auto& impl = *impl_;
    const auto& order = std::get<galactic::TacticalLayerCommand>(command.payload);
    const auto player = impl.player(command.key.seat);
    const auto* issuer = impl.seat(command.key.seat);
    // Solo play only (TP-MP04 keeps lockstep and seat-controlled battles waiting for their tick); a story battle's scripts may
    // read the creation, a battle that has not begun has no frame to serve.
    if (!impl.child || impl.restoring_child || impl.role_pending() || impl.world().battle_ready_pending()
        || impl.world().multiplayer() || impl.world().seat_control() || impl.child->conflict.tactical.controllers
        || impl.child->conflict.tactical.story || !issuer || !issuer->active || player == 0
        || order.conflict != impl.child->conflict.id)
        return core::Result<bool>::success(false);
    const auto next = impl.child->sequences.find(player);
    auto decoded = decode_order(order, impl.child->conflict.tactical,
        {impl.child->session.completed_tick(), player, (next == impl.child->sequences.end() ? 0 : next->second) + 1}, command.key.seat);
    if (!decoded) return core::Result<bool>::failure(decoded.error());
    if (!std::holds_alternative<tactical::ReinforcePayload>(decoded.value().payload))
        return fail<bool>("only a reinforcement call-in is serviced in the paused frame");
    auto ran = impl.child->session.reinforce_in_paused_frame(decoded.value());
    if (!ran) return core::Result<bool>::failure(ran.error());
    if (!ran.value()) return core::Result<bool>::success(false);
    ++impl.child->sequences[player];
    impl.child->world_hash = sim::StateHash(impl.child->session.world().state_sha256());
    impl.executed.push_back(command);
    return core::Result<bool>::success(true);
}
core::Result<bool> GameSession::service_paused_battle(const galactic::GameCommand& command) {
    if (impl_->failure) return core::Result<bool>::failure(*impl_->failure);
    const auto* order = std::get_if<galactic::TacticalLayerCommand>(&command.payload);
    if (!order || !order->paused) return fail<bool>("only a paused-frame call-in is serviced between ticks");
    if (command.key.tick != impl_->tick) return fail<bool>("a paused-frame call-in belongs to the tick that has not run yet");
    if (auto admitted = admit_command(command); !admitted) return core::Result<bool>::failure(admitted.error());
    auto ran = run_paused_battle_command(command);
    if (ran && ran.value()) impl_->last.insert_or_assign(command.key.seat, std::pair{command.key.tick, command.key.sequence});
    return ran;
}
core::Result<void> GameSession::execute_invasion_accept(galactic::SeatId seat, sim::EntityId conflict, bool& summary_closed) {
    auto& impl = *impl_;
    const auto* issuer = impl.seat(seat);
    if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human || !impl.latest_result
        || !impl.latest_context || impl.latest_result->conflict != conflict || impl.child || impl.admission || impl.staged
        || !impl.waiting_admissions.empty()) return fail<void>("invasion offer is no longer available");
    const auto snapshot = impl.world().snapshot();
    auto offer = observe_invasion_offer(*impl.latest_result, *impl.latest_context, *snapshot,
        issuer->player, impl.world().native_invasion_available(), impl.summary_conflict == conflict);
    if (!offer.accept_permitted) return fail<void>("invasion offer has no permitted surviving transports");
    // Native admission sees the same unpaused return boundary as ordinary Continue.
    // A refusal restores this level; an acceptance by the summary's own seat ends the hold with it (below).
    struct RestoreSummaryPause {
        galactic::GalacticSession& world; bool held;
        ~RestoreSummaryPause() { if (held) (void)world.adjust_conflict_pause(true); }
    } restore_pause{impl.world(), impl.summary_conflict == conflict};
    if (restore_pause.held) {
        if (auto released = impl.world().adjust_conflict_pause(false); !released) return released;
    }
    // WGP-136: resolve missing identities first, cap the event before ownership
    // filtering, and never backfill filtered entries from beyond that cap.
    constexpr std::size_t accepted_limit = 127;
    std::vector<sim::EntityId> resolved;
    for (const auto& prepared : impl.latest_result->invasion_offers) for (const auto id : prepared.transports) {
        if (resolved.size() == accepted_limit) break;
        const bool exists = std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) {
            return std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == id; });
        });
        if (exists) resolved.push_back(id);
    }
    bool admitted_any{};
    for (const auto& row : offer.candidates) {
        std::vector<sim::EntityId> selected;
        for (const auto id : resolved)
            if (std::find(row.transports.begin(), row.transports.end(), id) != row.transports.end()) selected.push_back(id);
        if (selected.empty()) continue;
        // The InvasionAccept command is the journal entry: no native effect is appended for it.
        auto admitted = impl.world().admit_native_invasion_by_command(issuer->player, row.fleet, selected);
        if (!admitted) return core::Result<void>::failure(admitted.error());
        if (!admitted.value().admitted) return fail<void>("retained invasion admission refused");
        for (auto& prepared : impl.latest_result->invasion_offers)
            if (prepared.fleet == row.fleet && prepared.planet == row.planet) prepared.transports.clear();
        // No presentation reader polls the queue receipt. Its conflict owner keeps
        // pending requests alive until actual completion, then prunes them.
        if (auto released = impl.world().retire_native_invasion_by_command(admitted.value().request); !released) return released;
        admitted_any = true;
    }
    if (!admitted_any) return fail<void>("capped invasion selection has no eligible transports");
    for (auto& prepared : impl.latest_result->invasion_offers) prepared.transports.clear();
    // The recorded acceptance also closes its own seat's summary, as the ordinary Continue does.
    if (restore_pause.held && seat == impl.interactive_seat) {
        restore_pause.held = false; impl.summary_conflict = 0; summary_closed = true;
        impl.refresh_system_hold();
    }
    return core::Result<void>::success();
}
struct GameSession::StepContext {
    struct ForecastChoice {
        galactic::CommandOrderKey key;
        ConflictRoute route;
        ForecastTicket ticket;
    };
    std::optional<ForecastChoice> forecast_choice;
    GameTick out;
    sim::StateHash world_hash;
    std::vector<tactical::PlayerCommand> inputs;
    std::vector<galactic::GameCommand> galaxy_inputs;
    std::size_t published_conflict_events{};
    bool parent_mode_serviced{};
    bool controls_applied{};
    bool has_tick_input{};
    bool save_only{true};
    bool agreed_child_pacing{};
    bool tick_scope_open{}; // #8524: the galaxy's tick scope, closed by finish_step before the tick's snapshot is read
    Impl::StoryStepStart story_start; // WST-33/34: what the step's story service compares with
    bool hash_skipped{}; // #8432: this tick's galaxy step skipped its hash (StateHashPolicy::on_demand)
    std::vector<galactic::GameCommand> routed_battle_input;
};

bool GameSession::Impl::departs_battle(const galactic::GameCommand& command, const tactical::PlayerId leaving_player) const {
    const auto* leaving = seat(command.key.seat);
    return child && child->conflict.tactical.controllers && std::holds_alternative<galactic::SeatLeave>(command.payload)
        && leaving && leaving->active && leaving->kind == sim::SeatKind::human && leaving_player != 0;
}

// The one way a running battle hears of a seat that left or came back: live (a command in the tick) and at a load barrier
// (#10670). Call it after the galaxy applied the command. The boundary is queued in the child and runs on its next unpaused tick.
core::Result<void> GameSession::Impl::change_battle_control(const galactic::GameCommand& command,
    const tactical::PlayerId leaving_player, const bool departure, std::vector<core::Diagnostic>& diagnostics) {
    if (auto refreshed = refresh_battle_seats(!departure); !refreshed) { failure = refreshed.error(); return core::Result<void>::failure(*failure); }
    // #10602: a seat that rejoins a running battle takes its side back, as far as it dropped out of its policy.
    tactical::PlayerId returning_player{};
    if (child->conflict.tactical.controllers && std::holds_alternative<galactic::SeatRejoin>(command.payload)
        && seat(command.key.seat) && seat(command.key.seat)->active)
        // The side the seat fights for now: none for a seat that stays out or only watches, whose inactive
        // policy row must not be turned on.
        returning_player = player(command.key.seat);
    if ((departure && !seat(command.key.seat)->active) || returning_player != 0) {
        const auto side = returning_player != 0 ? returning_player : leaving_player;
        tactical::BattleControlPayload change;
        change.departed = command.key.seat;
        const auto& policy = *child->session.world().controller_policy();
        for (const auto& row : policy.seats) if (row.player == side) change.policy.seats.push_back(row);
        for (const auto& row : policy.factions) if (row.player == side) change.policy.factions.push_back(row);
        // A paused child may already own earlier departures. Fold
        // just this side's last boundary; no live disconnect is read.
        for (const auto& queued : child->controller_inputs) {
            auto decoded = tactical::decode_command_body(queued.body, child->conflict.tactical);
            if (!decoded) return core::Result<void>::failure(decoded.error());
            if (decoded.value().key.player_id == side)
                if (const auto* previous = std::get_if<tactical::BattleControlPayload>(&decoded.value().payload))
                    change.policy = previous->policy;
        }
        // A boundary only where the row changes: a departing seat that is still in the policy, a rejoining one
        // that is out of it.
        const bool returning = returning_player != 0;
        if (std::any_of(change.policy.seats.begin(), change.policy.seats.end(),
                [&](const auto& row) { return row.seat == command.key.seat && row.active != returning; })) {
            for (auto& row : change.policy.seats) if (row.seat == command.key.seat) row.active = returning;
            const bool humans = std::any_of(change.policy.seats.begin(), change.policy.seats.end(), [](const auto& row) {
                return row.active && row.kind == sim::SeatKind::human;
            });
            auto mode = tactical::FactionController::humans;
            bool unavailable{};
            if (!humans) {
                mode = tactical::FactionController::ai;
                const auto& state = world().seat_control();
                if (state) for (const auto& row : state->control.controllers)
                    if (row.player == side && row.dropout == galactic::FactionControl::passive)
                        mode = tactical::FactionController::passive;
                if (mode == tactical::FactionController::ai && !child->session.supports_battle_ai(side)) {
                    mode = tactical::FactionController::passive; unavailable = true;
                    diagnostics.push_back(fail<void>("child AI unavailable for " + std::to_string(side)
                        + ": side stays passive").error());
                }
            }
            bool ai_assigned{};
            for (auto& row : change.policy.seats) if (row.kind == sim::SeatKind::ai) {
                const auto* source = seat(row.seat);
                row.active = !humans && !unavailable && !ai_assigned
                    && (is_battle_fallback_seat(row.seat) || (source && source->kind == sim::SeatKind::ai));
                ai_assigned = ai_assigned || row.active;
            }
            if (!humans && !ai_assigned && !unavailable) {
                mode = tactical::FactionController::passive;
                diagnostics.push_back(fail<void>("no configured child AI seat for " + std::to_string(side)
                    + ": side stays passive").error());
            }
            if (change.policy.factions.size() != 1) return fail<void>("departure side has no controller faction");
            change.policy.factions.front().mode = mode;
            tactical::PlayerCommand transition{{0, side, 0}, {}, std::move(change)};
            transition.origin = tactical::CommandOrigin::engine;
            auto body = tactical::encode_command_body(transition, child->conflict.tactical);
            if (!body) return core::Result<void>::failure(body.error());
            child->controller_inputs.push_back({command.key, std::move(body).value(), 0});
        }
    }
    return core::Result<void>::success();
}

core::Result<void> GameSession::process_session_commands(StepContext& tick_context, const sim::PartitionExecutor& executor) {
    auto& impl = *impl_;
    auto& out = tick_context.out;
    auto& inputs = tick_context.inputs;
    auto& galaxy_inputs = tick_context.galaxy_inputs;
    auto& controls_applied = tick_context.controls_applied;
    auto& has_tick_input = tick_context.has_tick_input;
    auto& save_only = tick_context.save_only;
    // #10201: the paused-frame call-ins of this tick ran before its commands in the live session; a replay and a recording run
    // them here, first, in key order. A restore keeps its child as saved: it already holds them. Lockstep play never has them.
    for (auto at = impl.pending.lower_bound(galactic::CommandOrderKey{impl.tick, {}, 0});
        at != impl.pending.end() && at->first.tick == impl.tick;) {
        const auto* order = std::get_if<galactic::TacticalLayerCommand>(&at->second.payload);
        if (!order || !order->paused) { ++at; continue; }
        auto command = std::move(at->second);
        at = impl.pending.erase(at);
        if (tick_context.agreed_child_pacing) {
            out.diagnostics.push_back(fail<void>("a paused-frame call-in is refused in a lockstep session").error());
            continue;
        }
        if (!impl.restoring_child) {
            auto ran = run_paused_battle_command(command);
            if (!ran) return core::Result<void>::failure(ran.error());
            if (!ran.value()) return fail<void>("a recorded paused-frame call-in did not run");
        } else impl.executed.push_back(std::move(command));
    }
    // Agreed pause may retain tactical input at its original stamp. Session controls must still reach resume.
    std::vector<galactic::GameCommand> held;
    while (!impl.pending.empty() && (impl.pending.begin()->first.tick == impl.tick
        || (tick_context.agreed_child_pacing && impl.pending.begin()->first.tick < impl.tick))) {
        auto command = std::move(impl.pending.begin()->second);
        impl.pending.erase(impl.pending.begin());
        has_tick_input = true;
        save_only = save_only && std::holds_alternative<galactic::SaveRequest>(command.payload);
        if (const auto* closed = std::get_if<galactic::BattleSummaryAcknowledge>(&command.payload)) {
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human
                || command.key.seat != impl.interactive_seat || closed->conflict != impl.summary_conflict)
                out.diagnostics.push_back(fail<void>("summary acknowledgement does not match its owning seat and conflict").error());
            else if (auto released = impl.release_summary(); !released) return released;
        } else if (impl.summary_conflict && (std::holds_alternative<galactic::PauseGalaxy>(command.payload)
            || std::holds_alternative<galactic::ResumeGalaxy>(command.payload))) {
            if (std::holds_alternative<galactic::ResumeGalaxy>(command.payload) && impl.world().clock().pause_depth <= 1)
                out.diagnostics.push_back(fail<void>("summary pause requires its matching acknowledgement").error());
            else {
                auto controlled = impl.world().apply_session_controls(std::span(&command, 1), tick_context.agreed_child_pacing, controls_applied);
                controls_applied = true;
                if (!controlled) return controlled;
            }
        } else if (impl.conflict_pause && !impl.child && std::holds_alternative<galactic::ResumeGalaxy>(command.payload)
            && impl.world().clock().pause_depth <= 1) {
            // #7798: the pending battle owns the last pause level until the player decides; a resume would unfreeze the galaxy.
            out.diagnostics.push_back(fail<void>("a pending battle keeps the galaxy paused until it is decided").error());
        } else if (const auto* order = std::get_if<galactic::TacticalLayerCommand>(&command.payload)) {
            if (tick_context.agreed_child_pacing && child_paused()
                && (!impl.child || !impl.child->conflict.tactical.controllers)) {
                held.push_back(std::move(command));
                continue;
            }
            const auto player = impl.player(command.key.seat);
            const auto* issuer = impl.seat(command.key.seat);
            if (!impl.child || impl.role_pending() || impl.world().battle_ready_pending() || !issuer || !issuer->active || order->conflict != impl.child->conflict.id || player == 0)
                out.diagnostics.push_back(fail<void>("queued command's battle ended before execution").error());
            else {
                auto decoded = decode_order(*order, impl.child->conflict.tactical,
                    {impl.child->session.completed_tick(), player,
                        impl.child->conflict.tactical.controllers ? 0 : ++impl.child->sequences[player]}, command.key.seat);
                if (!decoded) out.diagnostics.push_back(order->opcode == tactical::command_opcode_debug
                    ? console_refusal(decoded.error(), command.key.seat) : decoded.error());
                else if ((impl.world().seat_control() || tick_context.agreed_child_pacing) && issuer->kind == galactic::SeatKind::human
                    && !human_battle_route(decoded.value(), impl.child->conflict.tactical, impl.reserve_admission(player)))
                    out.diagnostics.push_back(fail<void>("human battle seat cannot issue engine-only orders").error());
                else if (std::holds_alternative<tactical::RetreatPayload>(decoded.value().payload)
                    && !seat_may_order_retreat(impl.world().seats(), impl.child->conflict, command.key.seat))
                    // #8823 (owner rule 1): a joiner may not start or cancel a retreat while a human of the side's own faction
                    // plays it. Decided here from the agreed seat table and bindings, so every peer refuses the same order.
                    out.diagnostics.push_back(fail<void>("a joiner may not order a retreat of a side with a human of its own faction").error());
                else {
                    if (impl.child->conflict.tactical.controllers) {
                        auto producer = tactical::decode_command_body(order->body, impl.child->conflict.tactical, player);
                        auto body = tactical::encode_command_body(decoded.value(), impl.child->conflict.tactical);
                        if (!producer || !body) return !producer ? core::Result<void>::failure(producer.error())
                            : core::Result<void>::failure(body.error());
                        impl.child->controller_inputs.push_back({command.key, std::move(body).value(), producer.value().key.sequence});
                        impl.executed.push_back(std::move(command));
                        continue;
                    }
                    inputs.push_back(std::move(decoded).value());
                    if (tick_context.agreed_child_pacing) {
                        tick_context.routed_battle_input.push_back(std::move(command));
                        continue;
                    }
                }
            }
        } else if (const auto* choice = std::get_if<galactic::BattleChoice>(&command.payload)) {
            auto ticket = impl.forecast_orders.extract(command.key);
            const auto diagnostics_before = out.diagnostics.size();
            const auto* issuer = impl.seat(command.key.seat);
            const auto human_side = [&](auto player) {
                return std::any_of(impl.world().seats().begin(), impl.world().seats().end(), [&](const auto& seat) {
                    return seat.active && seat.kind == galactic::SeatKind::human && seat.player == player;
                });
            };
            if (!impl.admission || !impl.conflict_pause || choice->conflict != impl.admission->conflict.id || !issuer || !issuer->active
                || issuer->kind != galactic::SeatKind::human
                || (impl.admission->arbitration.route != ConflictRoute::vote
                    && impl.admission->arbitration.route != ConflictRoute::pending_tactical)
                || (issuer->player != impl.admission->conflict.invader && issuer->player != impl.admission->conflict.defender)
                // #14112: a waiting land conflict has Auto-Resolve and no Begin, whatever forces the campaign's battles.
                || (impl.land_prompt(impl.admission->conflict) ? choice->tactical
                    : !choice->tactical && (impl.admission->arbitration.forced_tactical || impl.bypass_auto_resolve)))
                out.diagnostics.push_back(fail<void>("battle choice does not belong to this pending conflict or side").error());
            else if ((impl.multiplayer_vote_timeout || (human_side(impl.admission->conflict.invader) && human_side(impl.admission->conflict.defender)))
                && impl.votes.contains(issuer->player))
                // WGM-176/177: a side that already voted waits for its opponent (a co-op teammate's later choice is
                // refused: the first choice of a side is that side's vote). Decided here from the recorded votes,
                // the same on every peer, not from a local alert publication at submit time.
                out.diagnostics.push_back(fail<void>("battle choice is unavailable while waiting for the opponent").error());
            else {
                impl.votes[issuer->player] = choice->tactical;
                const auto& conflict = impl.admission->conflict;
                std::optional<bool> selected;
                if (impl.multiplayer_vote_timeout || (human_side(conflict.invader) && human_side(conflict.defender))) {
                    // Legacy callers supply their qualified owner. GCMP-06 services MP
                    // votes once in the agreed conflict tail, including ticks with no input.
                    if (impl.vote_progress && !impl.multiplayer_vote_timeout) {
                        auto progress = impl.vote_progress(conflict, impl.votes);
                        if (!progress) { impl.failure = progress.error(); return core::Result<void>::failure(*impl.failure); }
                        selected = progress.value();
                    }
                } else selected = choice->tactical;
                if (selected && !*selected && impl.admission->arbitration.forced_tactical && !impl.land_prompt(conflict)) {
                    out.diagnostics.push_back(fail<void>("vote result cannot bypass forced tactical selection").error());
                    selected.reset();
                }
                if (selected) {
                    auto route = impl.tactical_selection(conflict, *selected, impl.admission->arbitration.forced_tactical);
                    if (!route) out.diagnostics.push_back(route.error());
                    else if (!route.value()) {
                        if (!ticket.empty() && !choice->tactical)
                            tick_context.forecast_choice.emplace(command.key, impl.admission->arbitration.route, std::move(ticket.mapped()));
                        impl.admission->arbitration.route = ConflictRoute::instant_auto;
                    }
                    else {
                        if (impl.interactive_seat.value && impl.conflict_zoom_applies(conflict))
                            impl.admission->arbitration.route = ConflictRoute::tactical;
                        else {
                            auto selection = select_pending_battle(true, executor);
                            if (!selection) out.diagnostics.push_back(selection.error());
                        }
                    }
                }
            }
            out.battle_choice_responses.push_back({choice->conflict, command.key.seat,
                out.diagnostics.size() == diagnostics_before ? std::string{} : out.diagnostics.back().message});
        } else if (const auto* change = std::get_if<galactic::SetAutoResolve>(&command.payload)) {
            const auto* issuer = impl.seat(command.key.seat);
            if (impl.world().multiplayer() || !issuer || !issuer->active || issuer->kind != galactic::SeatKind::human)
                out.diagnostics.push_back(fail<void>("only a solo player may change auto-resolve").error());
            else if (const auto why = galactic::auto_resolve_selection_refusal(change->selection); !why.empty())
                out.diagnostics.push_back(fail<void>(why).error());
            else {
                const auto& initial = impl.world().setup().auto_resolve_selection;
                // Only admissions spanning a change need storage. Preserve the first pin across repeated changes.
                auto previous = std::move(impl.pinned_rules);
                impl.pinned_rules.clear();
                const auto pin = [&](const RecordedAdmission& admitted) {
                    const auto id = admitted.conflict.id;
                    const auto found = previous.find(id);
                    impl.pinned_rules.emplace(id, found == previous.end() ? impl.solver_override.value_or(initial) : found->second);
                };
                if (impl.admission) pin(*impl.admission);
                for (const auto& admitted : impl.waiting_admissions) pin(admitted);
                for (const auto& admitted : impl.queued_admissions) pin(admitted);
                impl.solver_override = change->selection;
                if (change->selection.solver == galactic::AutoResolveSolverId::modern && impl.resolver_inputs) {
                    impl.resolver_notes_wanted = true;
                    begin_auto_resolver_profiles(*impl.resolver_inputs); // #14030: the next modern battle waits for it if it must
                }
            }
        } else if (const auto* retreat = std::get_if<galactic::PendingBattleRetreat>(&command.payload)) {
            // DEV-43 (#9634): the side withdraws from the open prompt. The gate is the one the prompt's view shows, decided from
            // the agreed state at this tick on every peer; a refusal changes nothing and names its reason.
            const auto offer = impl.admission && impl.admission->conflict.id == retreat->conflict
                ? impl.pending_retreat_offer(impl.seat(command.key.seat))
                : PendingRetreatOffer{false, PendingRetreatRefusal::not_pending, 0};
            if (!offer.offered)
                out.diagnostics.push_back(fail<void>(std::string("retreat is unavailable for this pending conflict: ")
                    + to_string(offer.refusal)).error());
            else if (auto done = execute_pending_retreat(command.key.seat, executor); !done) return done;
        } else if (const auto* accept = std::get_if<galactic::InvasionAccept>(&command.payload)) {
            bool summary_closed{};
            auto accepted = execute_invasion_accept(command.key.seat, accept->conflict, summary_closed);
            if (!accepted) out.diagnostics.push_back(accepted.error());
            out.invasion_accept_responses.push_back({accept->conflict, command.key.seat,
                accepted ? std::string{} : accepted.error().message, summary_closed});
        } else if (const auto* opened = std::get_if<galactic::CorruptionDialogOpened>(&command.payload)) {
            if (impl.gui_click_tick != impl.tick) { impl.gui_click_tick = impl.tick; impl.gui_clicks_this_tick.clear(); }
            const auto* issuer = impl.seat(command.key.seat);
            if (!impl.child && issuer && issuer->active && issuer->kind == galactic::SeatKind::human && issuer->player) {
                if (++impl.gui_clicks_this_tick[command.key.seat] > galactic::max_gui_clicks_per_tick)
                    out.diagnostics.push_back(fail<void>("corruption dialog notice dropped: too many story clicks from one seat in one tick").error());
                else if (impl.world().corruption_dialog_admitted(issuer->player, opened->planet)) {
                    // WST-140: the ability's own dialog first raises STORY_GENERIC corruption_dialog for every plot; the
                    // information-only dialog does not.
                    if (impl.story_engine && impl.world().corruption_dialog_prepared(issuer->player, opened->planet))
                        if (auto told = impl.story_notice({std::nullopt, galactic::story::TextNotice{galactic::story::Text::generic,
                                "corruption_dialog", std::nullopt}}); !told) {
                            impl.failure = told.error(); return core::Result<void>::failure(*impl.failure);
                        }
                    const auto planet = impl.story_planets.find(opened->planet);
                    if (planet != impl.story_planets.end()) {
                        auto told = impl.story_notice({issuer->player, galactic::story::TextNotice{
                            galactic::story::Text::open_corruption, planet->second, std::nullopt}});
                        if (!told) { impl.failure = told.error(); return core::Result<void>::failure(*impl.failure); }
                    }
                }
            }
        } else if (const auto* click = std::get_if<galactic::GuiClick>(&command.payload)) {
            if (impl.gui_click_tick != impl.tick) { impl.gui_click_tick = impl.tick; impl.gui_clicks_this_tick.clear(); }
            // WST-37: the click reaches the plots of the seat that issued it, at the agreed tick on every peer. It changes
            // no world state itself; only the story's events and rewards do. A seat without a player is ignored.
            // The seat's own galactic player. (impl.player() is the battle roster and is 0 on the galaxy map, which
            // rejected every galactic click until #5857.)
            const auto* issuer = impl.seat(command.key.seat);
            const galactic::PlayerId player = issuer ? issuer->player : 0;
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human || player == 0)
                out.diagnostics.push_back(fail<void>("GUI click from a seat that cannot raise story events").error());
            else if (++impl.gui_clicks_this_tick[command.key.seat] > galactic::max_gui_clicks_per_tick)
                out.diagnostics.push_back(fail<void>("GUI click dropped: more than " + std::to_string(galactic::max_gui_clicks_per_tick)
                    + " clicks from one seat in one tick (a story click loop?)").error());
            else if (impl.child && impl.child_story && galactic::story::generic_click_name(click->component).empty()
                && !click->component.starts_with(galactic::story::select_planet_click)
                && (player == impl.child->conflict.invader || player == impl.child->conflict.defender)) {
                // WST-37: a battle player's running mode is the story battle, so its plot hears the command bar, not the
                // galaxy's. A seat outside the battle is still on the galaxy map and takes the path below.
                impl.child_story->click(player, click->component);
            } else if (impl.story_engine) {
                // #10359, WST-140: the summary closing (WST-84 CLOSE_STORY_DIALOG), a mouse press and a fleet icon's drag ride the
                // click command; each is a STORY_GENERIC, not a click.
                const auto generic = galactic::story::generic_click_name(click->component);
                const bool named = !generic.empty();
                // WST-38: a planet selection rides it too and is a STORY_SELECT_PLANET. The original names no player for any of
                // them, so every plot hears it. With several human seats the acting seat's plots do, and for a control's click
                // also the plots no human seat owns: a mod keeps its button handling in a script faction's plot (#11433).
                const bool selected = click->component.starts_with(galactic::story::select_planet_click);
                std::optional<galactic::PlayerId> recipient = player;
                std::vector<galactic::PlayerId> unseated;
                {
                    std::set<galactic::PlayerId> humans;
                    std::size_t human_seats{};
                    for (const auto& seat : impl.world().seats())
                        if (seat.kind == galactic::SeatKind::human) { ++human_seats; humans.insert(seat.player); }
                    if (human_seats == 1) recipient.reset();
                    else if (!selected && !named) for (const auto& plot : impl.story_engine->state().subplots)
                        if (!humans.contains(plot.owner) && std::find(unseated.begin(), unseated.end(), plot.owner) == unseated.end())
                            unseated.push_back(plot.owner);
                }
                galactic::story::Payload payload = galactic::story::TextNotice{galactic::story::Text::click_gui, click->component, std::nullopt};
                if (named) {
                    std::string name(generic);
                    for (auto& c : name) c = static_cast<char>(core::ascii_lower(static_cast<unsigned char>(c)));
                    payload = galactic::story::TextNotice{galactic::story::Text::generic, std::move(name), std::nullopt};
                }
                if (selected) {
                    const auto digits = std::string_view(click->component).substr(galactic::story::select_planet_click.size());
                    galactic::PlanetId id{};
                    std::from_chars(digits.data(), digits.data() + digits.size(), id);
                    // An id that is no planet of this galaxy names nothing, so only events for any planet hear it.
                    const auto planet = impl.story_planets.find(id);
                    payload = galactic::story::ViewNotice{galactic::story::View::select_planet,
                        planet == impl.story_planets.end() ? std::string{} : planet->second};
                }
                const auto before = impl.story_engine->triggered_sequence();
                auto told = impl.story_notice({recipient, payload});
                for (const auto owner : unseated) if (told) told = impl.story_notice({owner, payload});
                if (const auto through = impl.story_engine->triggered_sequence(); through != before)
                    impl.clicked_triggers.push_back({before, through, command.key.seat.value});
                if (told && !named && !selected) told = impl.forward_tray_call(player, command.key.seat, &click->component); // runs in this step
                if (!told) { impl.failure = told.error(); return core::Result<void>::failure(*impl.failure); }
            }
        } else if (std::holds_alternative<galactic::TrayRefresh>(command.payload)) {
            // docs/ui/tray-lua-api.md: the seat's screen lost its tray filter; its player's scripts apply it again. It
            // counts with the seat's clicks, so it cannot flood a step.
            if (impl.gui_click_tick != impl.tick) { impl.gui_click_tick = impl.tick; impl.gui_clicks_this_tick.clear(); }
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human || issuer->player == 0)
                out.diagnostics.push_back(fail<void>("tray refresh from a seat without a build tray").error());
            else if (++impl.gui_clicks_this_tick[command.key.seat] > galactic::max_gui_clicks_per_tick)
                out.diagnostics.push_back(fail<void>("tray refresh dropped: too many from one seat in one tick").error());
            else if (auto called = impl.forward_tray_call(issuer->player, command.key.seat, nullptr); !called) {
                impl.failure = called.error(); return core::Result<void>::failure(*impl.failure);
            }
        } else if (const auto* spoken = std::get_if<galactic::StorySpeechDone>(&command.payload)) {
            // WST-109: a seat's presentation finished the front story line. It leaves the queue at the agreed tick on every
            // peer and its STORY_SPEECH_DONE reaches every plot; the rewards it triggers run in this step's story service. A
            // line that is no longer at the front was killed meanwhile or reported by another seat first: nothing changes.
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human)
                out.diagnostics.push_back(fail<void>("story speech report from a seat without a presentation").error());
            else if (impl.story_engine) {
                if (const auto line = impl.story_engine->finish_speech(spoken->line)) {
                    auto told = impl.story_speech_done(*line);
                    if (!told) { impl.failure = told.error(); return core::Result<void>::failure(*impl.failure); }
                }
            }
        } else if (const auto* movie = std::get_if<galactic::StoryMovieDone>(&command.payload)) {
            // WST-73: a seat's presentation finished the story's full-screen movie. A late or repeated report changes nothing.
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human)
                out.diagnostics.push_back(fail<void>("story movie report from a seat without a presentation").error());
            else if (auto told = impl.story_movie_done(movie->movie); !told) {
                impl.failure = told.error(); return core::Result<void>::failure(*impl.failure);
            }
        } else if (const auto* spoken = std::get_if<galactic::StoryBattleSpeechDone>(&command.payload)) {
            // WST-121: the same report for the running story battle's own speech queue, at the agreed tick on every peer. A
            // report for another battle, or after this one ended, changes nothing.
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human)
                out.diagnostics.push_back(fail<void>("story speech report from a seat without a presentation").error());
            else if (impl.child && impl.child_story && impl.child->conflict.id == spoken->conflict) {
                if (auto done = impl.child_story->speech_finished(spoken->line); !done) {
                    impl.failure = done.error(); return core::Result<void>::failure(*impl.failure);
                }
            }
        } else if (const auto* escape = std::get_if<galactic::StoryEscape>(&command.payload)) {
            // WST-122: Escape during the running story battle's cinematic reaches its plot's script.
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human)
                out.diagnostics.push_back(fail<void>("story escape from a seat without a presentation").error());
            else if (impl.child && impl.child_story && impl.child->conflict.id == escape->conflict) impl.child_story->escape();
        } else if (const auto* begin = std::get_if<galactic::StoryLandMissionBegin>(&command.payload)) {
            // WST-123: Begin on the banner of the pending land mission plays it as won (WST-116) and then settles the mission
            // as a won battle would, so its corruption begins after the mission's story, as in the original.
            const auto* issuer = impl.seat(command.key.seat);
            const auto& pending = impl.pending_land_mission;
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human || !pending
                || pending->request != begin->request || issuer->player != pending->invader)
                out.diagnostics.push_back(fail<void>("no land mission of this seat waits for its Begin").error());
            else {
                const auto mission = *pending;
                impl.pending_land_mission.reset();
                auto played = impl.play_story_mission_won(mission.attacker, mission.plot);
                if (played) played = impl.world().finish_corruption_mission(mission.request, galactic::CorruptionMissionState::succeeded);
                if (!played) { impl.failure = played.error(); return core::Result<void>::failure(*impl.failure); }
            }
        } else if (const auto* zoomed = std::get_if<galactic::ConflictZoomDone>(&command.payload)) {
            // #9377: the seat's camera finished the conflict zoom-in. Only the waiting conflict is released; anything else
            // (a late or duplicate report, a conflict that already retired, a seat without a presentation) changes nothing.
            const auto* issuer = impl.seat(command.key.seat);
            if (!issuer || !issuer->active || issuer->kind != galactic::SeatKind::human)
                out.diagnostics.push_back(fail<void>("conflict zoom report from a seat without a presentation").error());
            else if (command.key.seat == impl.interactive_seat && impl.conflict_zoom_waiting()
                && impl.admission->conflict.id == zoomed->conflict) impl.zoom_released = zoomed->conflict;
        } else if (const auto* withdraw = std::get_if<galactic::AutoResolveWithdraw>(&command.payload)) {
            const auto* issuer = impl.seat(command.key.seat);
            const auto progress = auto_resolve_progress();
            if (!impl.admission || !impl.conflict_pause || !issuer || !issuer->active
                || issuer->kind != galactic::SeatKind::human || !progress
                || withdraw->conflict != impl.admission->conflict.id || progress->conflict != withdraw->conflict
                || impl.withdrawing_player || !impl.auto_withdraw || !impl.auto_withdraw(withdraw->conflict, issuer->player))
                out.diagnostics.push_back(fail<void>("withdrawal is unavailable for this conflict").error());
            else impl.withdrawing_player = issuer->player;
        } else if (impl.child) {
            const auto binding = std::find_if(impl.child->conflict.seats.begin(), impl.child->conflict.seats.end(),
                [&](const auto& row) { return row.seat == command.key.seat; });
            if (outside_battle_clock(command)) {
                out.diagnostics.push_back(fail<void>("a seat outside the battle cannot change its clock").error());
                impl.executed.push_back(std::move(command));
                continue;
            }
            if (tick_context.agreed_child_pacing && std::holds_alternative<galactic::ResumeGalaxy>(command.payload)
                && impl.child->owns_pause && impl.world().clock().pause_depth <= 1) {
                out.diagnostics.push_back(fail<void>("the active child owns the remaining galactic pause").error());
                impl.executed.push_back(std::move(command));
                continue;
            }
            if (std::holds_alternative<galactic::PauseGalaxy>(command.payload)
                || std::holds_alternative<galactic::ResumeGalaxy>(command.payload)
                || std::holds_alternative<galactic::SetSpeed>(command.payload)
                || std::holds_alternative<galactic::SaveRequest>(command.payload)
                || std::holds_alternative<galactic::SeatLeave>(command.payload)
                || std::holds_alternative<galactic::SeatRejoin>(command.payload)
                || std::holds_alternative<galactic::SeatKick>(command.payload)
                || std::holds_alternative<galactic::JoinBattleSide>(command.payload)
                || std::holds_alternative<galactic::BattleViewReady>(command.payload)) {
                const auto leaving_player = impl.player(command.key.seat);
                const bool departure = impl.departs_battle(command, leaving_player);
                // Canonical seat order: a departure/choice takes effect before later inputs.
                auto controlled = impl.world().apply_session_controls(std::span(&command, 1),
                    !tick_context.agreed_child_pacing || impl.child->owns_pause, controls_applied);
                controls_applied = true;
                if (!controlled) { impl.failure = controlled.error(); return core::Result<void>::failure(*impl.failure); }
                if (auto changed = impl.change_battle_control(command, leaving_player, departure, out.diagnostics); !changed) return changed;
                impl.child->galaxy_hash = impl.galaxy_hash().value();
            }
            else {
                // #9283: a seat that stays out of the battle gives independent paused-galaxy orders. The galaxy keeps its system
                // hold; the order commits at once, in this canonical order, on every peer, or is refused with a visible reason.
                const auto* issuer = impl.seat(command.key.seat);
                const bool stays_out = tick_context.agreed_child_pacing && issuer && issuer->active
                    && issuer->kind == galactic::SeatKind::human && issuer->player != 0 && !impl.role_pending()
                    && (binding == impl.child->conflict.seats.end() || binding->player == 0);
                const auto snapshot = impl.world().snapshot();
                const auto verdict = stayout_order_verdict(command.payload, impl.child->conflict, *snapshot, issuer ? issuer->player : galactic::PlayerId{});
                if (!stays_out || !verdict.kind_allowed)
                    out.diagnostics.push_back(fail<void>("galactic action is unavailable while a child is active").error());
                else if (verdict.refusal) out.diagnostics.push_back(fail<void>(*verdict.refusal).error());
                else {
                    const auto limit = impl.child->conflict.tactical.first_free_entity_id.value_or(0);
                    auto applied = impl.world().apply_held_command(command, executor, limit);
                    if (!applied) {
                        if (applied.error().code == galactic::diagnostic_codes::worker_failure) { impl.failure = applied.error(); return core::Result<void>::failure(*impl.failure); }
                        out.diagnostics.push_back(applied.error());
                    } else {
                        impl.child->galaxy_hash = impl.galaxy_hash().value();
                    }
                }
            }
        } else if (const auto* console = std::get_if<galactic::DebugConsoleCommand>(&command.payload)) {
            // DC-3 #8377: gated again here, identically on every peer, then latched, then run by the verb's executor row.
            auto problem = galactic::debug_console_admission_problem(impl.world().setup(), console->verb, console->version,
                console->args.size());
            if (const auto* typist = impl.seat(command.key.seat); problem.empty())
                problem = galactic::debug_console_issuer_problem(*console, typist ? typist->player : galactic::PlayerId{});
            const auto* executor_row = find_debug_verb_executor(console->verb);
            if (!problem.empty() || !executor_row)
                out.diagnostics.push_back(fail<void>("debug command refused: " + std::string(problem.empty() ? "no executor" : problem)).error());
            else {
                impl.debug_used.record(command.key.tick, console->verb);
                const auto diagnostics_before = out.diagnostics.size();
                if (executor_row->route == DebugVerbRoute::campaign_effect) {
                    // DC-5 #8378: the trusted writers journal what applied; a replayed step takes it from that journal instead.
                    if (!impl.world().replaying_native_effects()) {
                        if (!impl.debug_verbs)
                            out.diagnostics.push_back(fail<void>("debug command refused: no debug executor is bound").error());
                        else if (auto applied = impl.debug_verbs(impl.world(), *console, executor); !applied)
                            out.diagnostics.push_back(applied.error());
                    }
                } else {
                    auto local = command; local.key.tick = impl.world().completed_tick();
                    if (impl.scripts) galaxy_inputs.push_back(local);
                    else if (auto submitted = impl.world().submit(local); !submitted) out.diagnostics.push_back(submitted.error());
                }
                if (out.diagnostics.size() == diagnostics_before)
                    out.debug_announcements.push_back({command.key.seat, impl.debug_used.count, console->verb,
                        command.key.sequence, executor_row->route != DebugVerbRoute::campaign_effect});
            }
        } else {
            auto local = command; local.key.tick = impl.world().completed_tick();
            if (impl.scripts) galaxy_inputs.push_back(local);
            else if (auto submitted = impl.world().submit(local); !submitted) out.diagnostics.push_back(submitted.error());
        }
        impl.executed.push_back(std::move(command));
    }
    for (auto& command : held) impl.pending.emplace(command.key, std::move(command));
    return core::Result<void>::success();
}
bool GameSession::child_paused() const noexcept {
    return impl_->child && impl_->world().clock().pause_depth > (impl_->child->owns_pause ? 1U : 0U);
}
bool GameSession::outside_battle_clock(const galactic::GameCommand& command) const noexcept {
    if (!impl_->child) return false;
    const auto& seats = impl_->child->conflict.seats;
    const auto binding = std::find_if(seats.begin(), seats.end(), [&](const auto& row) { return row.seat == command.key.seat; });
    if (binding == seats.end() || binding->player != 0) return false;
    if (const auto* speed = std::get_if<galactic::SetSpeed>(&command.payload)) return speed->tactical;
    return impl_->world().multiplayer() && (std::holds_alternative<galactic::PauseGalaxy>(command.payload)
        || std::holds_alternative<galactic::ResumeGalaxy>(command.payload));
}
// TL-20: a story battle's Reinforce_Unit, as each creation runs (with a parent galaxy, the original does this inside the call):
// make the unit's galactic object at the planet, then remove the owner's first same-type galactic object that is not at the
// battle's planet (a scripted removal, no battle death) and cancel the type's scheduled returns. A unit the galaxy cannot
// place (a placement the spawner refused, one that makes no object of its own included, or no identity room) stays a
// battle-only reinforcement and nothing else changes; a spawner that fails is a session error. Each creation is taken once,
// in command order; a restored battle's saved rows stand for its first creations. The return settles the objects.
core::Result<void> GameSession::Impl::bring_story_reinforcements(const sim::PartitionExecutor& executor) {
    auto& battle = *child;
    if (!battle.conflict.tactical.story) return core::Result<void>::success(); // only a story battle marks its creations
    const auto executed = battle.session.world().executed_commands();
    bool changed = false;
    for (; battle.reinforcement_scan < executed.size(); ++battle.reinforcement_scan) {
        const auto* created = std::get_if<tactical::ScriptCreateObjectPayload>(&executed[battle.reinforcement_scan].payload);
        if (created == nullptr || (created->reinforcement & tactical::script_creation_reinforcement) == 0) continue;
        if (battle.reinforcements_seen++ < battle.story_reinforcements.size()) continue;
        const bool kept = (created->reinforcement & tactical::script_creation_kept) != 0;
        sim::EntityId object{};
        std::string refusal = story_spawner ? "no identity room below the battle's own" : "no story spawner is bound";
        // The galaxy makes it from the identities below the battle's own (the story battle's reserved block, #9283's rule).
        constexpr sim::EntityId placement_room = 256;
        const auto first = battle.conflict.tactical.first_free_entity_id;
        if (story_spawner && first && world().next_entity_id() < *first && *first - world().next_entity_id() >= placement_room) {
            auto made = story_spawner(world(), created->owner, battle.conflict.planet, created->type, executor);
            if (!made) return core::Result<void>::failure(made.error());
            object = made.value().object;
            refusal = made.value().refusal.empty() ? "the spawner made no object and gave no reason" : made.value().refusal;
        }
        if (object) {
            std::optional<sim::EntityId> elsewhere;
            for (const auto& actor : world().snapshot()->actor_records())
                if (!actor.dead && !actor.delete_pending && actor.original_type == created->type && actor.owner == created->owner
                    && actor.planet != battle.conflict.planet && actor.id != object && (!elsewhere || actor.id < *elsewhere))
                    elsewhere = actor.id;
            if (elsewhere) if (auto gone = world().despawn_script_object(*elsewhere); !gone) return gone;
            const auto before = return_state.heroes.size();
            std::erase_if(return_state.heroes, [&](const auto& record) { return record.type == created->type; });
            if (return_state.heroes.size() != before) world().sync_victory_hero_returns(return_state.heroes);
        } else if (kept) return_notes.push_back("the kept reinforcement of type " + std::to_string(created->type)
            + " for player " + std::to_string(created->owner) + " has no galactic object at planet "
            + std::to_string(battle.conflict.planet) + " (" + refusal + "); it leaves with the battle");
        battle.story_reinforcements.push_back({created->identity, object, kept});
        changed = true;
    }
    if (changed) {
        auto hash = galaxy_hash();
        if (!hash) return core::Result<void>::failure(hash.error());
        battle.galaxy_hash = std::move(hash).value();
    }
    return core::Result<void>::success();
}
// WGT-84: a child's record is written when the child is finished and goes when it is sold or killed, so the order of these events
// decides, and a battle that is saved keeps its records in the galaxy's own journal and state. A linked battle writes none.
bool GameSession::Impl::records_pad_children() {
    return child->conflict.linked_mission_options.empty() && services(child->conflict).built && world().setup().control
        && !repeats_recording() && !reconstructing_native_notices; // a repeated battle: the journal holds its records already
}
core::Result<void> GameSession::Impl::record_pad_children(const std::span<const tactical::StandingPadChild> before,
    const std::span<const std::pair<sim::EntityId, tactical::PlayerId>> gone) {
    auto& battle = *child;
    const auto now = battle.session.world().pad_children();
    if (std::equal(before.begin(), before.end(), now.begin(), now.end(),
        [](const auto& a, const auto& b) { return a.child.entity_id == b.child.entity_id; })) return core::Result<void>::success();
    const auto changes = services(battle.conflict).built(battle.conflict, battle.session.world(), before, gone);
    if (!changes) return core::Result<void>::failure(changes.error());
    const auto& control = *world().setup().control;
    if (std::none_of(control.planets.begin(), control.planets.end(), [&](const auto& row) { return row.planet == battle.conflict.planet; }))
        return core::Result<void>::success();
    for (const auto& row : changes.value().removed)
        if (auto done = world().remove_tactical_built_structure(battle.conflict.planet, row.type, row.position); !done) return done;
    for (const auto& row : changes.value().built) {
        // A map's own player is no galactic owner. The child of an ally's pad is recorded for the child's owner (WBP-05).
        if (std::none_of(control.players.begin(), control.players.end(), [&](const auto& player) { return player.player == row.owner; })) continue;
        if (auto done = world().add_tactical_built_structure(battle.conflict.planet, row, row.owner); !done) return done;
    }
    auto hash = galaxy_hash();
    if (!hash) return core::Result<void>::failure(hash.error());
    battle.galaxy_hash = std::move(hash).value();
    return core::Result<void>::success();
}
core::Result<void> GameSession::step_child(StepContext& tick_context, const sim::PartitionExecutor& executor) {
    auto& impl = *impl_;
    auto& out = tick_context.out;
    auto& world_hash = tick_context.world_hash;
    auto& inputs = tick_context.inputs;
    auto& controls_applied = tick_context.controls_applied;
    auto& has_tick_input = tick_context.has_tick_input;
    auto& save_only = tick_context.save_only;
    // A later pause in this same sealed tick must not discard earlier tactical orders.
    // Retain their session stamps; they route at the next unpaused child tick.
    for (std::size_t index = 0; index < tick_context.routed_battle_input.size(); ++index) {
        auto& command = tick_context.routed_battle_input[index];
        if (child_paused()) {
            const auto player = inputs[index].key.player_id;
            if (--impl.child->sequences[player] == 0) impl.child->sequences.erase(player);
            impl.pending.emplace(command.key, std::move(command));
        }
        else {
            // The nested replay key's sequence is producer metadata only (decode_order replaced its gameplay key).
            const auto& body = std::get<galactic::TacticalLayerCommand>(command.payload).body;
            auto producer = tactical::decode_command_body(body, impl.child->conflict.tactical, inputs[index].key.player_id);
            if (!producer) {
                impl.failure = producer.error();
                return core::Result<void>::failure(*impl.failure);
            }
            const auto producer_sequence = producer.value().key.sequence;
            out.tactical_input_executions.push_back({command.key.seat, producer_sequence, inputs[index].key.tick});
            impl.executed.push_back(std::move(command));
        }
    }
    if (tick_context.agreed_child_pacing && child_paused()) inputs.clear();
    if (controls_applied) for (const auto& event : impl.world().snapshot()->events())
        if (event.kind == galactic::GalacticEventKind::save_requested || event.kind == galactic::GalacticEventKind::save_rejected)
            out.save_events.push_back(event);
    // D11: the join is decided when every active uninvolved seat has chosen or the countdown ended, the same tick on every
    // peer (commands of this tick were applied above); the effective seat mapping and the initial split follow at once.
    if (impl.role_pending() && impl.world().resolve_battle_roles(impl.tick)) {
        if (auto refreshed = impl.refresh_battle_seats(); !refreshed) { impl.failure = refreshed.error(); return core::Result<void>::failure(*impl.failure); }
        impl.child->galaxy_hash = impl.galaxy_hash().value();
    }
    // #8449: the all-peers-ready gate. Once the roles are decided the child waits at tick zero for every active human fighter's
    // BattleViewReady (or the agreed deadline), the same tick on every peer.
    if (impl.world().battle_ready_pending() && impl.world().resolve_battle_ready(impl.tick))
        impl.child->galaxy_hash = impl.galaxy_hash().value();
    if (impl.restoring_child || impl.role_pending() || impl.world().battle_ready_pending() || (has_tick_input && save_only)
        || (tick_context.agreed_child_pacing && child_paused())) {
        // Recorded SaveRequest-only barriers reproduce paused-child saves without
        // advancing the child world or hosted Lua. Outer controls retain their tick.
        out.battle = impl.child->session.world().snapshot();
    } else {
    if (impl.child->conflict.tactical.controllers) {
        auto& queued = impl.child->controller_inputs;
        std::sort(queued.begin(), queued.end(), [](const auto& a, const auto& b) { return a.outer < b.outer; });
        for (const auto& input : queued) {
            auto decoded = tactical::decode_command_body(input.body, impl.child->conflict.tactical);
            if (!decoded) return core::Result<void>::failure(decoded.error());
            auto command = std::move(decoded).value();
            command.key.tick = impl.child->session.completed_tick();
            command.key.sequence = ++impl.child->sequences[command.key.player_id];
            if (!std::holds_alternative<tactical::BattleControlPayload>(command.payload))
                out.tactical_input_executions.push_back({input.outer.seat, input.producer_sequence, command.key.tick});
            inputs.push_back(std::move(command));
        }
        queued.clear();
    }
    if (impl.world().seat_control()) impl.child->session.set_order_admission([this](const authoritative::TacticalOrder& order) {
        // WGS-P07: delegated/manual control suppresses AI gameplay orders, while
        // engine-only story/reward effects retain their separate authority.
        const bool engine_effect = tactical::engine_effect(order.payload);
        if (impl_->child->conflict.tactical.controllers) {
            const auto& policy = impl_->child->session.world().controller_policy();
            for (const auto& faction : policy->factions) if (faction.player == order.issuer)
                return engine_effect || faction.mode == tactical::FactionController::ai;
        }
        return engine_effect || battle_controller(order.issuer) == galactic::FactionControl::ai;
    });
    const bool records = impl.records_pad_children();
    const auto pad_children = records ? impl.child->session.world().pad_children() : std::vector<tactical::StandingPadChild>{};
    auto stepped = impl.child->session.step(executor, inputs);
    if (!stepped) { impl.failure = stepped.error(); return core::Result<void>::failure(*impl.failure); }
    if (records) if (auto recorded = impl.record_pad_children(pad_children, stepped.value().world.deaths); !recorded) {
        impl.failure = recorded.error(); return core::Result<void>::failure(*impl.failure);
    }
    if (auto brought = impl.bring_story_reinforcements(executor); !brought) {
        impl.failure = brought.error(); return core::Result<void>::failure(*impl.failure);
    }
    out.battle = stepped.value().world.snapshot;
    out.asteroid_impacts = stepped.value().world.asteroid_impacts;
    out.damage_changes = std::move(stepped.value().world.damage_changes);
    out.land_notices = std::move(stepped.value().world.land_notices);
    out.duel_wins = std::move(stepped.value().world.duel_wins);
    out.battle_presentation = std::move(stepped.value().presentation);
    out.battle_scripts = stepped.value().scripts.diagnostics; // a copy: the fault lines below read them too
    world_hash = stepped.value().world.state_hash;
    impl.child->world_hash = world_hash;
    impl.child->script_hash = std::move(stepped.value().script_sha256);
    out.battle_state_hash = world_hash;
    out.diagnostics.insert(out.diagnostics.end(), stepped.value().refused_input.begin(), stepped.value().refused_input.end());
    out.diagnostics.insert(out.diagnostics.end(), stepped.value().world.diagnostics.begin(), stepped.value().world.diagnostics.end());
    // #8454: what the battle's scripts ran into (an engine call refused, an uncaught error that ends a thread) is published
    // with the step like the galactic scripts' faults, so the log and the degradation summary see it. Observation only:
    // never an input, a hash or a reason to stop the battle. One line per distinct fault per battle (as a skirmish logs
    // them), with the count of this step's instances.
    {
        std::map<std::pair<std::string, std::string>, std::size_t> counted;
        for (const auto& row : stepped.value().scripts.diagnostics) ++counted[{row.code, row.message}];
        for (const auto& [text, count] : counted) {
            if (impl.child->reported_script_faults.size() >= Impl::Child::max_reported_script_faults
                || !impl.child->reported_script_faults.insert(text).second) continue;
            core::Diagnostic note; note.code = text.first;
            note.severity = text.first == "EAWR-SCRIPT-0216" || text.first == "EAWR-SCRIPT-0217"
                ? core::Severity::warning : core::Severity::error;
            note.message = "battle script at tick " + std::to_string(stepped.value().scripts.tick) + ": " + text.second
                + (count > 1 ? " (" + std::to_string(count) + " instances)" : std::string{});
            note.source_id = core::degradation::campaign_source();
            out.diagnostics.push_back(std::move(note));
        }
    }
    for (const auto& [id, killer] : stepped.value().world.deaths) impl.child->killers[id] = killer;
    const auto& outcome = impl.child->session.world().outcome();
    if (outcome && stepped.value().world.completed_tick > outcome->end_tick) {
        if (auto returned = reconcile_child_return(tick_context, executor); !returned) return returned;
    }
    }
    return core::Result<void>::success();
}
// #14112: the landing is cancelled before any shot. The companies never left their transports, so nothing returns through a
// battle result: no loss, no story or AI battle notice, no summary. The conflict closes as an undecided one does.
core::Result<void> GameSession::Impl::call_off_invasion() {
    const auto conflict = admission->conflict;
    std::vector<galactic::GalacticSession::CalledOffForce> returning;
    for (const auto& force : conflict.forces)
        if (force.owner == conflict.invader && force.carrier) returning.push_back({force.id, force.parent, force.carrier});
    auto called = world().call_off_invasion(conflict.id, conflict.planet, conflict.invader, returning);
    if (called && conflict_pause) called = world().adjust_conflict_pause(false);
    if (!called) { failure = called.error(); return called; }
    conflict_pause = false;
    pinned_rules.erase(conflict.id);
    ended.insert(conflict.id);
    entry_fallback.erase(conflict.id);
    admission.reset(); zoom_released = 0; votes.clear(); vote_started.reset(); withdrawing_player = 0;
    refresh_system_hold();
    return core::Result<void>::success();
}
core::Result<void> GameSession::execute_pending_retreat(const galactic::SeatId seat, const sim::PartitionExecutor& executor) {
    auto& impl = *impl_;
    std::vector<sim::EntityId> roster;
    PendingRetreatRules rules;
    const auto* issuer = impl.seat(seat);
    if (!impl.pending_retreat_offer(issuer, &roster, &rules).offered || !impl.admission)
        return fail<void>("pending retreat is not available");
    if (impl.land_prompt(impl.admission->conflict)) return impl.call_off_invasion();
    const auto conflict = impl.admission->conflict;
    const auto player = issuer->player;
    const auto opponent = player == conflict.invader ? conflict.defender : conflict.invader;
    const bool space = conflict.layer == BattleLayer::space;
    // WGT-36/43: one synchronized draw per eligible persistent unit, last to first. No battle exists, so the stream is the
    // conflict's own (the child seed of the session seed and the conflict identity, the same derivation a battle starts from),
    // advanced with the battle's word algorithm. Retreat-protection modifiers come from battle abilities and are none here.
    auto actors = rules.actors;
    for (auto& actor : actors) actor.live = std::find(roster.begin(), roster.end(), actor.id) != roster.end();
    std::uint64_t stream = child_seed(impl.world().setup().seed, conflict.id);
    auto attrition = tactical::retreat_attrition(actors, player, rules.attrition_factor, rules.protection, [&stream] {
        stream += 0x9e3779b97f4a7c15ULL;
        auto word = stream;
        word = (word ^ (word >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        word = (word ^ (word >> 27U)) * 0x94d049bb133111ebULL;
        return static_cast<std::uint32_t>((word ^ (word >> 31U)) & 32767U);
    });
    if (!attrition) { impl.failure = attrition.error(); return core::Result<void>::failure(*impl.failure); }
    const std::set<sim::EntityId> attrited(attrition.value().destroyed.begin(), attrition.value().destroyed.end());
    // WR-47/77: a completed space retreat leaves behind, and destroys, the retreating side's deployed objects that are not in the
    // retreat roster (an orbital station, a unit that cannot hyperspace); riders follow their carrier through the return's
    // container closure and undeployed reserves are untouched. The land default (LC-77: every unit is safe, no attrition draw)
    // destroys nothing; its specialized overrides stay unverified (U-LC-8, #1460).
    const auto left_behind = [&](const ConflictForce& force) {
        return pending_retreat_left_behind(conflict, force, player, std::find(roster.begin(), roster.end(), force.id) != roster.end());
    };
    BattleResult result;
    result.conflict = conflict.id; result.winner = opponent; result.retreat_player = player;
    // The planet's starbase stands in the battle as its station; the retreating side's station is destroyed with the retreat
    // (RP-09 / WR-51), whatever its force role, and the stored base is cleared by the return (WGM-57). The other side's stays
    // (#12776). The side decides, not the battle's stand-in: only a chosen Fight makes that, so the prompt usually has none.
    result.station_level = space && station_side(conflict) == player ? 0 : conflict.station_level;
    const auto station_of_player = [&](const ConflictForce& force) { return pending_retreat_station_of(conflict, force, player); };
    for (const auto& force : conflict.forces) {
        const bool station = station_of_player(force);
        const bool lost = attrited.contains(force.id) || left_behind(force) || (station && !force.destroy_after_tactical);
        ForceResult row; row.id = force.id;
        row.disposition = force.destroy_after_tactical ? ForceDisposition::destroy_after_tactical
            : lost ? ForceDisposition::destroyed : ForceDisposition::survived;
        row.hero_defeated = force.hero && lost;
        if (row.disposition == ForceDisposition::survived && force.owner == player) row.disposition = ForceDisposition::retreated;
        if (station) result.station_level = 0;
        if (force.id == conflict.superweapon && lost) { result.superweapon_destroyed = true; result.superweapon_killer = 0; }
        result.forces.push_back(row);
        if (lost && !force.destroy_after_tactical)
            result.casualties.push_back({force.id, force.tactical_type ? force.tactical_type : force.type, force.type, force.owner, 0});
    }
    // A pending land invasion is withdrawn by the invader's orbit fleet (a space retreat result); the land defender leaves by
    // the surface path (WGM-62). The return plan reads the layer, so the invader's plan reads the space one.
    auto planned_conflict = conflict;
    if (!space && player == conflict.invader) planned_conflict.layer = BattleLayer::space;
    auto planned = plan_tactical_return(planned_conflict, std::move(result), *impl.world().snapshot());
    if (!planned) { impl.failure = planned.error(); return core::Result<void>::failure(*impl.failure); }
    planned.value().surface_base_first = false; // WGM-62: nothing was played
    auto final_result = planned.value().result;
    if (impl.hero_resolver) for (std::size_t i = 0; i < conflict.forces.size(); ++i) {
        if (!final_result.forces[i].hero_defeated) continue;
        auto defeat = impl.hero_resolver(conflict, conflict.forces[i], final_result.forces[i], *impl.world().snapshot());
        if (!defeat) { impl.failure = defeat.error(); return core::Result<void>::failure(*impl.failure); }
        if (!defeat.value()) continue;
        for (auto& companion : defeat.value()->companions) {
            companion.dead = std::binary_search(planned.value().destroyed.begin(), planned.value().destroyed.end(), companion.id);
            companion.deletion_pending = companion.dead;
        }
        auto scheduled = schedule_hero_defeat(*defeat.value(), executor);
        if (!scheduled) { impl.failure = scheduled.error(); return core::Result<void>::failure(*impl.failure); }
        planned.value().destroyed.insert(planned.value().destroyed.end(), scheduled.value().destroyed_companions.begin(), scheduled.value().destroyed_companions.end());
    }
    std::sort(planned.value().destroyed.begin(), planned.value().destroyed.end());
    planned.value().destroyed.erase(std::unique(planned.value().destroyed.begin(), planned.value().destroyed.end()), planned.value().destroyed.end());
    core::Result<void> reconciled = core::Result<void>::success();
    if (impl.world().setup().control) {
        const auto parties = resolve_conflict_parties(nullptr, {.admitted = &conflict});
        const bool retreating_fleet = holds_live_fleet(*impl.world().snapshot(), conflict.planet, final_result.retreat_player,
            planned.value().destroyed, planned.value().despawned);
        auto returned = build_control_battle_return(conflict, final_result, parties, final_result.station_level, retreating_fleet);
        for (std::size_t i = 0; i < conflict.forces.size(); ++i) {
            const auto disposition = final_result.forces[i].disposition;
            if (disposition == ForceDisposition::destroyed || disposition == ForceDisposition::destroy_after_tactical
                || disposition == ForceDisposition::despawned) returned.destroyed.push_back(conflict.forces[i].id);
            // #13789: the invader wins the ground without a battle; its living transports land as after a played one.
            else if (returned.land && returned.winner == conflict.invader
                && landing_transport(conflict, conflict.forces[i], disposition, impl.world().setup())
                && landed_or_in_orbit(conflict.forces[i], conflict, *impl.world().snapshot()))
                returned.surviving_invaders.push_back({conflict.forces[i].id, conflict.forces[i].type, conflict.forces[i].owner});
        }
        if (returned.land && player == conflict.defender) order_invasion_survivors(returned, impl.world(), conflict.id);
        reconciled = impl.world().apply_control_battle(returned);
    }
    if (reconciled) reconciled = apply_tactical_return(impl.world(), planned_conflict, planned.value(), impl.return_state, executor);
    if (reconciled && impl.services(conflict).apply) reconciled = impl.services(conflict).apply(impl.world(), conflict, final_result);
    if (reconciled) reconciled = impl.world().finish_native_invasion(conflict.id, final_result.winner);
    if (!reconciled) { impl.failure = reconciled.error(); return core::Result<void>::failure(*impl.failure); }
    if (auto noticed = impl.battle_story(conflict.planet, conflict.layer, final_result.winner, player); !noticed) {
        impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
    }
    if (auto noticed = impl.battle_notice(GalacticAiBattleKind::returned, conflict, &final_result); !noticed) {
        impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
    }
    impl.latest_result = final_result; impl.latest_context = conflict;
    impl.return_state.structure_markers = conflict.structure_markers;
    // The prompt is decided and nothing was fought: release the pause the pending conflict held and close its state, as the
    // end of select_pending_battle does for an auto-resolved conflict.
    impl.pinned_rules.erase(conflict.id);
    impl.ended.insert(conflict.id);
    if (impl.conflict_pause) {
        auto resumed = impl.world().adjust_conflict_pause(false);
        if (!resumed) { impl.failure = resumed.error(); return core::Result<void>::failure(*impl.failure); }
        impl.conflict_pause = false;
    }
    impl.entry_fallback.erase(conflict.id);
    impl.admission.reset(); impl.zoom_released = 0; impl.votes.clear(); impl.vote_started.reset(); impl.withdrawing_player = 0;
    impl.refresh_system_hold();
    return core::Result<void>::success();
}
core::Result<void> GameSession::reconcile_child_return(StepContext& tick_context, const sim::PartitionExecutor& executor) {
    auto& impl = *impl_;
    auto& out = tick_context.out;
    out.result = impl.result();
    auto replay = impl.child->session.record();
    // TL-20: the galactic objects the battle's reinforcements made when they ran. A temporary one leaves with the battle (a
    // scripted removal, before the return plans); a kept one that arrived with none of its units standing is a battle loss
    // with the others; a kept one still standing or still waiting to arrive is in the galaxy already and takes the ordinary return with its side.
    std::vector<sim::EntityId> fallen_reinforcements;
    {
        const auto references = impl.child->session.world().script_references();
        const auto alive = [&](sim::EntityId id) { return id && static_cast<bool>(impl.world().snapshot()->current_type(id)); };
        for (const auto& row : impl.child->story_reinforcements) {
            if (!alive(row.object)) continue;
            // One that still waits to arrive was never in the battle.
            const bool fallen = row.kept && !creation_standing(references, row.identity)
                && !impl.child->session.world().waiting_creation_owner(row.identity);
            // A corruption mission's return applies no losses (WGM-81): there a fallen one is removed with the temporary ones.
            if (!row.kept || (fallen && impl.child->conflict.corruption_mission)) {
                if (auto gone = impl.world().despawn_script_object(row.object); !gone) {
                    impl.failure = gone.error(); return core::Result<void>::failure(*impl.failure);
                }
            } else if (fallen) fallen_reinforcements.push_back(row.object);
        }
    }
    bool return_weapon_killed = false;
    // #8766: a superweapon a script removed is neither destroyed nor still alive: no superweapon return runs for it.
    const bool weapon_was_alive = !out.result->superweapon_destroyed
        && std::none_of(out.result->forces.begin(), out.result->forces.end(), [&](const auto& force) {
            return force.id == impl.child->conflict.superweapon && force.disposition == ForceDisposition::despawned;
        });
    if (impl.world().victory() && impl.child->conflict.superweapon && weapon_was_alive) {
        const auto& conflict = impl.child->conflict;
        const auto weapon = std::find_if(conflict.forces.begin(), conflict.forces.end(), [&](const auto& force) { return force.id == conflict.superweapon; });
        if (weapon != conflict.forces.end() && weapon->owner != out.result->winner) {
            const auto& killers = impl.world().victory()->context.superweapon_killers;
            for (std::size_t i = 0; i < conflict.forces.size(); ++i)
                if (conflict.forces[i].owner == out.result->winner && out.result->forces[i].disposition == ForceDisposition::survived
                    && std::find(killers.begin(), killers.end(), conflict.forces[i].type) != killers.end()) { return_weapon_killed = true; break; }
            if (return_weapon_killed) {
                // WGS-28: feed the weapon casualty into the existing return commit once.
                const auto index = static_cast<std::size_t>(weapon - conflict.forces.begin());
                out.result->forces[index].disposition = ForceDisposition::destroyed;
                out.result->forces[index].final_blow_player = out.result->winner;
                out.result->superweapon_destroyed = true; out.result->superweapon_killer = out.result->winner;
            } else out.result->retreat_player = out.result->winner;
        }
    }
    const auto& context = impl.child->conflict;
    if (impl.services(context).decorate) {
        auto decorated = impl.services(context).decorate(context, impl.child->session.world(), *out.result);
        if (!decorated) { impl.failure = decorated.error(); return core::Result<void>::failure(*impl.failure); }
    }
    // L-55 (#8532): the battle's GlobalValue registry continues the campaign's: written back before the campaign services again.
    if (impl.child_globals->write_back) {
        auto written = impl.child_globals->write_back();
        if (!written) { impl.failure = written.error(); return core::Result<void>::failure(*impl.failure); }
    }
    const auto& battle = impl.child->session.world();
    const auto companies = land_company_strengths(context, *impl.world().snapshot(), battle.units(),
        impl.child->killers, battle.motion().companies);
    auto planned = context.corruption_mission ? core::Result<TacticalReturnPlan>::success({*out.result, {}, {}, {}, {}})
        : plan_tactical_return(context, *out.result, *impl.world().snapshot(),
            battle.outcome()->condition == sim::tactical::VictoryCondition::story_forced,
            companies, battle.motion().companies.threshold);
    if (!planned) { impl.failure = planned.error(); return core::Result<void>::failure(*impl.failure); }
    auto controllers = impl.child_story ? impl.child_story->final_controllers() : GameSession::BattleAiTypes{};
    to_galactic_players(*impl.world().snapshot(), context, impl.story_factions, planned.value(), &controllers);
    out.result = planned.value().result;
    if (impl.hero_resolver && !context.corruption_mission) for (std::size_t i = 0; i < context.forces.size(); ++i) {
        if (!out.result->forces[i].hero_defeated) continue;
        auto defeat = impl.hero_resolver(context, context.forces[i], out.result->forces[i], *impl.world().snapshot());
        if (!defeat) { impl.failure = defeat.error(); return core::Result<void>::failure(*impl.failure); }
        if (!defeat.value()) continue;
        for (auto& companion : defeat.value()->companions) {
            companion.dead = std::binary_search(planned.value().destroyed.begin(), planned.value().destroyed.end(), companion.id);
            // WGM-79 / WGCH-69: a script removal leaves no live passenger to block the return
            // or to kill again for a whole-team respawn. Keep it out of scoring deaths.
            const auto& despawned = planned.value().despawned;
            companion.deletion_pending = companion.dead || std::binary_search(despawned.begin(), despawned.end(), companion.id);
        }
        auto scheduled = schedule_hero_defeat(*defeat.value(), executor);
        if (!scheduled) { impl.failure = scheduled.error(); return core::Result<void>::failure(*impl.failure); }
        planned.value().destroyed.insert(planned.value().destroyed.end(), scheduled.value().destroyed_companions.begin(), scheduled.value().destroyed_companions.end());
    }
    planned.value().destroyed.insert(planned.value().destroyed.end(), fallen_reinforcements.begin(), fallen_reinforcements.end());
    std::sort(planned.value().destroyed.begin(), planned.value().destroyed.end());
    planned.value().destroyed.erase(std::unique(planned.value().destroyed.begin(), planned.value().destroyed.end()), planned.value().destroyed.end());
    auto reconciled = impl.world().reconcile_battle(impl.child->session.world().next_entity_id(),
        impl.tick + 1, impl.child->session.completed_tick());
    if (reconciled && impl.world().setup().control && !impl.child->conflict.corruption_mission) {
        const auto& conflict = impl.child->conflict;
        const auto parties = resolve_conflict_parties(nullptr, {.admitted = &conflict});
        // WGM-57: a space return without a tactical station clears the stored base.
        const auto station_level = conflict.layer != BattleLayer::land && !conflict.station ? 0 : out.result->station_level;
        const bool retreating_fleet = holds_live_fleet(*impl.world().snapshot(), conflict.planet, out.result->retreat_player,
            planned.value().destroyed, planned.value().despawned);
        auto returned = build_control_battle_return(conflict, *out.result, parties, station_level, retreating_fleet);
        for (std::size_t i = 0; i < conflict.forces.size(); ++i) {
            const auto& force = conflict.forces[i]; const auto& result = out.result->forces[i];
            // A donor still holds passengers until the transfer commit. Control removal would erase them recursively.
            const auto& deferred = planned.value().regroup_losses;
            if (std::binary_search(deferred.begin(), deferred.end(), force.id)) continue;
            // #8670: a despawned stand-in leaves the control layer like a destroyed one (the casualty list never names it).
            if (result.disposition == ForceDisposition::destroyed || result.disposition == ForceDisposition::destroy_after_tactical
                || result.disposition == ForceDisposition::despawned)
                returned.destroyed.push_back(force.id);
            else if (returned.land && landing_transport(conflict, force, result.disposition, impl.world().setup()))
                returned.surviving_invaders.push_back({force.id, force.type, force.owner});
        }
        if (returned.land && returned.winner == conflict.invader) order_invasion_survivors(returned, impl.world(), conflict.id);
        reconciled = impl.world().apply_control_battle(returned);
    }
    if (reconciled && !context.corruption_mission && impl.world().victory() && impl.child->conflict.superweapon && weapon_was_alive) {
        const auto& conflict = impl.child->conflict;
        const auto weapon = std::find_if(conflict.forces.begin(), conflict.forces.end(), [&](const auto& force) { return force.id == conflict.superweapon; });
        if (weapon != conflict.forces.end()) {
            const auto loser = beaten_side(conflict, out.result->winner);
            reconciled = impl.world().apply_superweapon_victory_return(weapon->owner, out.result->winner, loser, return_weapon_killed);
        }
    }
    if (reconciled && context.corruption_mission) reconciled = impl.world().finish_corruption_mission(context.corruption_request,
        out.result->winner == context.invader ? galactic::CorruptionMissionState::succeeded : galactic::CorruptionMissionState::failed);
    if (reconciled && !context.corruption_mission) reconciled = apply_tactical_return(impl.world(), context, planned.value(), impl.return_state, executor);
    if (reconciled) reconciled = impl.world().reset_player_stances(); // #6819, as above
    if (reconciled && !context.corruption_mission) {
        const auto hero_loss = [&](const ConflictForce& hero, const std::span<const sim::EntityId> removed) {
            using Lost = core::Result<std::vector<sim::EntityId>>;
            if (!impl.hero_resolver) return Lost::success({});
            ForceResult loss; loss.id = hero.id; loss.disposition = ForceDisposition::destroyed; loss.hero_defeated = true;
            auto defeat = impl.hero_resolver(context, hero, loss, *impl.world().snapshot());
            if (!defeat) return Lost::failure(defeat.error());
            if (!defeat.value() || (!defeat.value()->named && !defeat.value()->structure)) return Lost::success({});
            for (auto& companion : defeat.value()->companions) {
                companion.dead = std::binary_search(removed.begin(), removed.end(), companion.id);
                companion.deletion_pending = companion.dead;
            }
            auto scheduled = schedule_hero_defeat(*defeat.value(), executor);
            if (!scheduled) return Lost::failure(scheduled.error());
            return Lost::success({scheduled.value().destroyed_companions.begin(), scheduled.value().destroyed_companions.end()});
        };
        reconciled = apply_linked_resolution(impl.world(), context, out.result->winner, hero_loss, executor);
    }
    if (reconciled && !context.corruption_mission && impl.services(context).apply) reconciled = impl.services(context).apply(impl.world(), context, *out.result);
    if (reconciled && !context.corruption_mission) reconciled = impl.world().finish_native_invasion(context.id, out.result->winner);
    if (!reconciled) { impl.failure = reconciled.error(); return core::Result<void>::failure(*impl.failure); }
    if (!context.corruption_mission) out.result->invasion_offers = tactical_invasion_offers(context, *out.result, *impl.world().snapshot());
    if (!context.corruption_mission) if (auto noticed = impl.battle_story(context.planet, context.layer, out.result->winner,
        beaten_side(context, out.result->winner)); !noticed) {
        impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
    }
    if (auto noticed = impl.battle_notice(GalacticAiBattleKind::returned, context, &*out.result); !noticed) {
        impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
    }
    if (auto finished = impl.finish_story_battle(*out.result, controllers); !finished) {
        impl.failure = finished.error(); return core::Result<void>::failure(*impl.failure);
    }
    impl.latest_result = *out.result; impl.latest_context = context;
    if (!context.corruption_mission) impl.return_state.structure_markers = context.structure_markers;
    // `context` is the child's own record and dies with the child below: keep what the return reads afterwards.
    const auto returned_conflict = context.id;
    const auto returned_invader = context.invader, returned_defender = context.defender;
    const bool screen_skipped = battle_end_screen_skipped(context);
    impl.last_battle = std::move(replay);
    impl.world().end_battle_roles();
    impl.timelines->historical = impl.timelines->child;
    impl.timelines->historical_slot = std::move(impl.timelines->child_slot);
    impl.timelines->historical_slot->retired = true;
    impl.timelines->child.reset();
    impl.pinned_rules.erase(impl.child->conflict.id);
    impl.ended.insert(impl.child->conflict.id); impl.child.reset();
    if (impl.conflict_pause) {
        auto resumed = impl.world().adjust_conflict_pause(false);
        if (!resumed) { impl.failure = resumed.error(); return core::Result<void>::failure(*impl.failure); }
        impl.conflict_pause = false;
    }
    // WGP-81: a story-linked or corruption-mission battle opens no battle-end screen, so nothing holds the galaxy for it; the
    // story hears battle_end_closed at its next service (WST-114).
    if (screen_skipped) {
        if (impl.story_engine) impl.pending_battle_end = true;
    } else if (auto held = impl.hold_summary(returned_conflict, returned_invader, returned_defender); !held) {
        return held;
    }
    impl.refresh_system_hold();
    return core::Result<void>::success();
}
core::Result<void> GameSession::step_galaxy(StepContext& tick_context, const sim::PartitionExecutor& executor) {
    auto& impl = *impl_;
    auto& out = tick_context.out;
    auto& galaxy_inputs = tick_context.galaxy_inputs;
    auto& parent_mode_serviced = tick_context.parent_mode_serviced;
    auto& published_conflict_events = tick_context.published_conflict_events;
    struct TailReset {
        galactic::GalacticSession& world;
        ~TailReset() { world.set_conflict_tail_handler({}); }
    } tail_reset{impl.world()};
    parent_mode_serviced = true;
    impl.world().set_timeline_service([owner = &impl](const auto& inputs) { return owner->update_galaxy_timeline(inputs); });
    // GFS-15/GFD-26: the outer tail below owns the frame timer only for conflict services or a victory
    // monitor (the condition that advances it there, and the barrier lag hosted scripts see). A tail
    // installed only for pending hero returns leaves the timer with the galaxy step.
    const bool outer_timer = impl.conflict_services || impl.world().victory();
    if (impl.conflict_services || !impl.return_state.heroes.empty()) impl.world().set_conflict_tail_handler([&](galactic::GalacticSession&) -> core::Result<void> {
        auto placement = impl.hero_placement;
        auto structures = impl.hero_structures;
        if (impl.live_hero_returns.place) placement = [&](const auto& record, const auto planet) {
            return impl.live_hero_returns.place(impl.world(), record, planet, executor);
        };
        if (impl.live_hero_returns.structures) structures = [&](const auto& record) {
            return impl.live_hero_returns.structures(impl.world(), record, executor);
        };
        // #10031: the due pass leaves one line per hero that came back, and one per record it erased without a placement.
        const auto hero_before = impl.return_state.heroes;
        std::vector<std::pair<sim::EntityId, galactic::PlanetId>> hero_placed;
        // WGM-136: a successful due placement notifies the local owner's respawn cue (runtime only).
        if (placement) placement = [&impl, &hero_placed, placed = std::move(placement)](const galactic::HeroReturnRecord& record, const galactic::PlanetId planet) {
            auto result = placed(record, planet);
            if (result && result.value()) { hero_placed.emplace_back(record.defeated, planet); impl.world().note_hero_respawned(record.owner, planet, record.type); }
            return result;
        };
        // Retain this snapshot while placement publishes replacement snapshots.
        const auto hero_snapshot = impl.world().snapshot();
        const auto hero_count = impl.return_state.heroes.size();
        if (auto serviced = galactic::service_hero_returns(impl.return_state.heroes, impl.world().clock().galactic_frame,
            impl.world().clock().pause_depth != 0, hero_snapshot->planets(), placement,
            structures); !serviced) return serviced;
        if (impl.return_state.heroes.size() != hero_count)
            impl.world().sync_victory_hero_returns(impl.return_state.heroes);
        for (const auto& row : hero_before) {
            if (std::any_of(impl.return_state.heroes.begin(), impl.return_state.heroes.end(), [&](const auto& kept) { return kept.defeated == row.defeated; })) continue;
            const auto placed = std::find_if(hero_placed.begin(), hero_placed.end(), [&](const auto& entry) { return entry.first == row.defeated; });
            impl.hero_notes.push_back("hero respawn: type " + std::to_string(row.type) + " of player " + std::to_string(row.owner)
                + (placed != hero_placed.end() ? " returned at planet " + std::to_string(placed->second) : std::string(" record erased without a placement (no owned planet or backing structure left, WGM-109)"))
                + " at frame " + std::to_string(impl.world().clock().galactic_frame) + " (due " + std::to_string(row.deadline) + ")");
        }
        if (!impl.conflict_services) return core::Result<void>::success();
        const auto tail_snapshot = impl.world().snapshot();
        // WGM-43 / GFD-18: the conflict tail receives the arrival in this frame,
        // announces it, and returns before the next eligible arbitration invocation.
        const auto commit_admissions = [&]() -> core::Result<void> {
            for (const auto& entry : impl.queued_admissions) {
                auto reserved = impl.world().reserve_conflict_entities(*entry.conflict.tactical.first_free_entity_id);
                if (!reserved) return reserved;
                // WST-50: a linked story battle takes the place of an ordinary battle at its planet that nothing has entered
                // yet (the original's single pending battle is already taken by the story's), live and in a replay alike.
                if (!entry.conflict.linked_mission_options.empty()) {
                    const auto superseded = [&](const RecordedAdmission& other) {
                        return other.conflict.planet == entry.conflict.planet && other.conflict.linked_mission_options.empty();
                    };
                    if (impl.admission && !impl.conflict_pause && superseded(*impl.admission)) impl.admission.reset();
                    std::erase_if(impl.waiting_admissions, superseded);
                }
                impl.admissions.push_back(entry); impl.waiting_admissions.push_back(entry);
                for (const auto& force : entry.conflict.forces)
                    out.conflict_events.push_back({impl.tick, galactic::GalacticEventKind::combat_imminent, {},
                        force.id, 0, entry.conflict.id, galactic::GalacticRejectReason::none});
                if (entry.conflict.layer == BattleLayer::land && !entry.conflict.corruption_mission)
                    out.land_invasions.emplace(entry.conflict.id, entry.conflict.invader);
                out.conflict_events.push_back({impl.tick, galactic::GalacticEventKind::planet_combat_begin, {},
                    entry.conflict.planet, 0, entry.conflict.id, galactic::GalacticRejectReason::none});
            }
            impl.queued_admissions.clear(); return core::Result<void>::success();
        };
        const auto replay_entries = impl.replay_admissions.equal_range(impl.tick);
        const bool replaying_admission = replay_entries.first != replay_entries.second;
        for (auto replay = replay_entries.first; replay != replay_entries.second; ++replay) {
            auto queued = queue_conflict(replay->second.conflict, replay->second.arbitration);
            if (queued) queued = commit_admissions();
            if (!queued) { impl.failure = queued.error(); return core::Result<void>::failure(*impl.failure); }
        }
        impl.replay_admissions.erase(replay_entries.first, replay_entries.second);
        if (auto committed = commit_admissions(); !committed) { impl.failure = committed.error(); return core::Result<void>::failure(*impl.failure); }
        // WST-50: the story battle a LINK_TACTICAL asked for in the previous step is built and queued here, where every other
        // admission is, so a replay (which queues the recorded battle on this tick) reserves the same identities.
        if (impl.pending_story_battle && !impl.staged && !impl.child && !impl.unprompted_battle_waiting()) {
            const auto request = std::move(*impl.pending_story_battle);
            impl.pending_story_battle.reset();
            auto built = impl.story_battle_service ? impl.story_battle_service(*tail_snapshot, request, impl.world().next_entity_id())
                : core::Result<std::optional<RecordedAdmission>>::success(std::nullopt);
            if (!built) { impl.failure = built.error(); return core::Result<void>::failure(*impl.failure); }
            if (built.value()) {
                // WGM-174/185: forced tactical removes Auto-Resolve, but the participating solo player still presses
                // Begin. Leave unattended battles and links without a dialog on the direct route (WST-128).
                auto& entry = *built.value();
                const auto* local = impl.seat(impl.interactive_seat);
                if (local && local->active && local->kind == galactic::SeatKind::human
                    && (local->player == entry.conflict.invader || local->player == entry.conflict.defender)
                    && !linked_battle_starts_when_loaded(entry.conflict))
                    entry.arbitration.route = ConflictRoute::pending_tactical;
                auto queued = queue_conflict(std::move(entry.conflict), entry.arbitration);
                if (queued) queued = commit_admissions();
                if (!queued) {
                    auto text = "the story battle could not be queued: " + queued.error().message;
                    if (impl.story_reported.insert(text).second) impl.story_notes.push_back(std::move(text));
                }
            } else {
                auto text = std::string("the story battle's map or forces cannot be prepared; the battle is not fought");
                if (impl.story_reported.insert(text).second) impl.story_notes.push_back(std::move(text));
            }
        }
        if (impl.world().replaying_native_effects()) {
            if (auto replayed = impl.world().replay_native_invasion_service(); !replayed) return replayed;
        } else if (impl.layer(BattleLayer::land).services.native_admission && !impl.admission && !impl.staged && impl.waiting_admissions.empty()) {
            const auto* invasion = impl.world().pending_native_invasion();
            if (invasion && invasion->state == galactic::GalacticSession::NativeInvasion::State::pending) {
                const auto request = invasion->request;
                auto candidate = impl.layer(BattleLayer::land).services.native_admission(*impl.world().snapshot(), *invasion, impl.world().next_entity_id());
                if (!candidate) return core::Result<void>::failure(candidate.error());
                sim::EntityId conflict{};
                if (candidate.value()) {
                    const auto& record = candidate.value()->conflict;
                    if (record.layer != BattleLayer::land || record.planet != invasion->planet || record.invader != invasion->invader || record.defender != invasion->defender)
                        return fail<void>("native invasion admission differs from its retained owners/location");
                    conflict = record.id;
                    if (auto queued = queue_conflict(record, candidate.value()->arbitration); !queued) return queued;
                    if (auto committed = commit_admissions(); !committed) return committed;
                }
                if (auto dispatched = impl.world().dispatch_native_invasion(request, conflict); !dispatched) return dispatched;
            }
        }
        if (!replaying_admission && !impl.staged) {
            for (const auto& event : tail_snapshot->events()) {
                if (event.kind != galactic::GalacticEventKind::movement_conflict
                    && event.kind != galactic::GalacticEventKind::land_conflict_requested) continue;
                const auto layer = event.kind == galactic::GalacticEventKind::land_conflict_requested ? BattleLayer::land : BattleLayer::space;
                const auto& admission = impl.layer(layer).services.admission;
                if (!admission) continue;
                auto candidate = admission(*tail_snapshot, event, impl.world().next_entity_id());
                if (!candidate) { impl.failure = candidate.error(); return core::Result<void>::failure(*impl.failure); }
                if (!candidate.value()) continue;
                if (impl.land_prompt(candidate.value()->conflict)) remember_landing_fleets(candidate.value()->conflict, event, *tail_snapshot);
                auto queued = queue_conflict(candidate.value()->conflict, candidate.value()->arbitration);
                if (queued) queued = commit_admissions();
                if (!queued) { impl.failure = queued.error(); return core::Result<void>::failure(*impl.failure); }
            }
        }
        if (!impl.admission && !impl.waiting_admissions.empty()) {
            impl.admission = std::move(impl.waiting_admissions.front());
            impl.waiting_admissions.erase(impl.waiting_admissions.begin());
            if (impl.multiplayer_vote_timeout) {
                const auto& conflict = impl.admission->conflict;
                const auto human = [&](auto owner) {
                    return std::any_of(impl.world().seats().begin(), impl.world().seats().end(), [&](const auto& seat) {
                        return seat.active && seat.kind == galactic::SeatKind::human && seat.player == owner;
                    });
                };
                // GCMP D10 (owner update 10-21): every conflict with a human side votes
                // Begin / Auto-Resolve; the AI side never votes. BF-5's layer capability owns D3's refusal.
                const bool invader_human = human(conflict.invader), defender_human = human(conflict.defender);
                auto tactical = impl.tactical_selection(conflict, true, false);
                if (!tactical) { impl.failure = tactical.error(); return core::Result<void>::failure(*impl.failure); }
                impl.admission->arbitration.route = (!tactical.value() && !impl.land_prompt(conflict))
                    || (!invader_human && !defender_human) || impl.room_auto_resolves()
                    ? ConflictRoute::instant_auto : ConflictRoute::vote;
            }
        }
        const bool pause_held = impl.conflict_pause;
        if (impl.admission && impl.tick > impl.admission->entry_tick && !impl.conflict_pause
            && (!impl.conflict_gate || impl.conflict_gate(*impl.world().snapshot()))) {
            auto paused = impl.world().adjust_conflict_pause(true);
            if (!paused) { impl.failure = paused.error(); return core::Result<void>::failure(*impl.failure); }
            impl.conflict_pause = true;
            impl.refresh_system_hold();
            if (impl.multiplayer_vote_timeout) impl.vote_started = impl.tick;
            const auto& conflict = impl.admission->conflict;
            // WST-128: a linked battle that starts once loaded skips the pending step, so nothing announces it (no
            // battle-pending sound or music).
            // A multiplayer game keeps the alert for its vote.
            if (impl.multiplayer_vote_timeout || !linked_battle_starts_when_loaded(conflict))
                out.pending_alerts.emplace(conflict.id, PendingConflictAlert{
                    conflict.invader, conflict.defender, conflict.layer == BattleLayer::land});
            out.conflict_events.push_back({impl.tick, galactic::GalacticEventKind::conflict_pending, {},
                impl.admission->conflict.id, 0, impl.admission->conflict.planet, galactic::GalacticRejectReason::none});
        }
        if (impl.admission && impl.conflict_pause) {
            if (impl.multiplayer_vote_timeout) {
                // GCMP-09/D10: the completed tick's live seat policy decides
                // participation. A queued leave/rejoin must precede selection;
                // neither the network roster nor the voter map binds a child.
                auto& record = impl.admission->conflict;
                record.seats.clear();
                for (const auto& seat : impl.world().seats()) {
                    if (!seat.active) continue;
                    const auto player = seat.player == record.invader || seat.player == record.defender ? seat.player : 0;
                    if (seat.kind != galactic::SeatKind::human && !player) continue;
                    record.seats.push_back({seat.seat_id, player});
                }
                const auto human = [&](auto owner) {
                    return std::any_of(impl.world().seats().begin(), impl.world().seats().end(), [&](const auto& seat) {
                        return seat.active && seat.kind == galactic::SeatKind::human && seat.player == owner;
                    });
                };
                const bool invader_human = human(record.invader), defender_human = human(record.defender);
                // Admission may wait before selection. D3/D10 use the current
                // controllers for every route, including an initially one-human battle.
                auto tactical = impl.tactical_selection(record, true, false);
                if (!tactical) { impl.failure = tactical.error(); return core::Result<void>::failure(*impl.failure); }
                const bool land_prompt = impl.land_prompt(record);
                impl.admission->arbitration.route = (!tactical.value() && !land_prompt)
                    || (!invader_human && !defender_human) || impl.room_auto_resolves()
                    ? ConflictRoute::instant_auto : ConflictRoute::vote;
                if (impl.admission->arbitration.route == ConflictRoute::vote) {
                    // WGM-176: equality still waits. The session frontier advances
                    // while the strategic clock is paused; no peer wall clock participates.
                    if (impl.vote_started && !impl.untimed_votes() && impl.tick - *impl.vote_started > *impl.multiplayer_vote_timeout) {
                        // Owner decision 2026-12-14 (#10367, replaces the #9083 default): a side that did not vote by the deadline
                        // chooses Begin. The stock AutoResolveVoteDefaultToTactical = False is no longer consulted here.
                        static_cast<void>(impl.vote_default_tactical); // parsed and kept, no longer read by the timeout
                        // #14112: a land prompt has no Begin; the missing vote is Auto-Resolve and never calls the attack off.
                        const bool fallback = !land_prompt;
                        if (invader_human) impl.votes.try_emplace(record.invader, fallback);
                        if (defender_human) impl.votes.try_emplace(record.defender, fallback);
                    }
                    auto progress = impl.vote_progress(record, impl.votes);
                    if (!progress) return core::Result<void>::failure(progress.error());
                    if (progress.value()) impl.admission->arbitration.route = *progress.value()
                        ? ConflictRoute::tactical : ConflictRoute::instant_auto;
                }
            }
            // Guards must not abort matches: a forcing gate cannot start a fight the layer refuses (no land provider),
            // so the conflict settles through the solver, as the networked routes above do. A land prompt waits (#14112).
            if (impl.admission->arbitration.route == ConflictRoute::tactical
                || (impl.admission->arbitration.route == ConflictRoute::pending_tactical && !impl.land_prompt(impl.admission->conflict))) {
                auto tactical = impl.tactical_selection(impl.admission->conflict, true, false);
                if (!tactical) { impl.failure = tactical.error(); return core::Result<void>::failure(*impl.failure); }
                if (!tactical.value()) impl.admission->arbitration.route = ConflictRoute::instant_auto;
            }
            // CGS-28: a battle whose map is absent cannot be fought. With an Auto-Resolve choice the prompt stays; a forced
            // battle (no such choice) or a direct tactical route would never end, so the solver takes it. Decided from
            // saved state and frozen preparation only, the same on every peer and after a restore.
            if (const auto& absent = impl.services(impl.admission->conflict).map_absent;
                absent && !impl.land_prompt(impl.admission->conflict) && absent(impl.admission->conflict)) {
                auto& arbitration = impl.admission->arbitration;
                const bool waiting = arbitration.route == ConflictRoute::vote || arbitration.route == ConflictRoute::pending_tactical;
                if (arbitration.route == ConflictRoute::tactical
                    || (waiting && (arbitration.forced_tactical || impl.bypass_auto_resolve)))
                    arbitration.route = ConflictRoute::instant_auto;
            }
            const auto route = impl.admission->arbitration.route;
            const auto automatic = route == ConflictRoute::instant_auto || route == ConflictRoute::dialog_auto;
            // GFS-37: the AI still acts in the step the conflict pause begins, after this tail. A battle nobody was asked about is
            // set up in the next step, so its identities start above the AI's. A recorded battle starts on its recorded tick.
            const auto recorded = impl.replay_selected.find(impl.admission->conflict.id);
            const bool settled = pause_held || !impl.unprompted_battle_waiting()
                || (recorded != impl.replay_selected.end() && recorded->second.entry_tick == impl.tick);
            if (automatic || (route == ConflictRoute::tactical && settled && !impl.conflict_zoom_waiting())) {
                const auto& clicked = tick_context.forecast_choice;
                auto selected = select_pending_battle(!automatic, executor, clicked ? clicked->ticket : ForecastTicket{});
                if (clicked && !selected && selected.error().code == forecast_changed.key) {
                    const auto& choice = *clicked;
                    impl.admission->arbitration.route = choice.route;
                    impl.votes.clear();
                    // A replay has no local ticket. Never record the refused choice as an unconditional resolve.
                    std::erase_if(impl.executed, [&](const auto& command) { return command.key == choice.key; });
                    for (auto& response : out.battle_choice_responses) {
                        if (response.seat != choice.key.seat || !response.refusal.empty()) continue;
                        response.refusal = forecast_changed.english;
                        response.refusal_key = forecast_changed.key;
                    }
                    selected = core::Result<void>::success();
                }
                if (!selected) { impl.failure = selected.error(); return core::Result<void>::failure(*impl.failure); }
            }
        }
        impl.world().publish_conflict_events(out.conflict_events);
        published_conflict_events = out.conflict_events.size();
        return core::Result<void>::success();
    }, outer_timer);
    // WGS-99/142: the pending prompt (conflict pause held, nothing staged yet) is the only state that
    // admits the prebattle autosave; the live owner requests it one tick before the Begin choice runs.
    impl.world().set_prebattle_autosave_window(impl.admission.has_value() && impl.conflict_pause && !impl.staged && !impl.child
        && !impl.unprompted_battle_waiting());
    // WGM-07 deviation: the battle-summary (and any child) hold is a system hold, never a player pause.
    impl.refresh_system_hold();
    // #8432: a solo session that compares no tick hash skips the galaxy hash on an ordinary tick. A tick that starts or
    // holds a battle, and any run with the native oracle trace, keeps it; the world and the script bridge read the policy.
    tick_context.hash_skipped = impl.hash_policy == sim::StateHashPolicy::on_demand && !impl.child && !impl.staged
        && !game_session_detail::native_oracle_requested();
    impl.world().set_state_hash_policy(tick_context.hash_skipped ? sim::StateHashPolicy::on_demand : sim::StateHashPolicy::always);
    auto stepped = [&]() -> core::Result<galactic::GalacticTick> {
        if (!impl.scripts) return impl.world().step(executor, impl.staged.has_value() || impl.admission.has_value());
        auto hosted = impl.scripts->step(executor, galaxy_inputs, impl.staged.has_value() || impl.admission.has_value());
        if (!hosted) return core::Result<galactic::GalacticTick>::failure(hosted.error());
        // WST-57: a landing that no script ordered again waits while the next step's resident script can still order it. The recording
        // cannot end between the two.
        const bool none_due = !impl.scripts->has_story_residents() || !impl.world().replaying_native_effects();
        if (auto told = impl.tell_script_landings(none_due); !told) return core::Result<galactic::GalacticTick>::failure(told.error());
        out.diagnostics.insert(out.diagnostics.end(), hosted.value().refused_input.begin(), hosted.value().refused_input.end());
        for (const auto& routed : hosted.value().script_input) {
            if (routed.dropped) out.diagnostics.push_back(*routed.dropped);
            if (!routed.key) continue;
            // The bridge's accepted orders are part of the reconstruction envelope.
            auto recorded = *routed.accepted; recorded.key.tick = impl.tick;
            impl.executed.push_back(recorded);
            auto& last = impl.last[recorded.key.seat];
            last = std::max(last, std::pair(recorded.key.tick, recorded.key.sequence));
        }
        // Hosted AI faults used to be dropped while story and object faults were
        // forwarded. These are observer diagnostics, not native inputs.
        if (hosted.value().ai) {
            for (const auto& row : hosted.value().ai->diagnostics) {
                core::Diagnostic note; note.code = row.code;
                note.severity = row.code == "EAWR-SCRIPT-0216" || row.code == "EAWR-SCRIPT-0217"
                    ? core::Severity::warning : core::Severity::error;
                note.message = "AI script instance " + std::to_string(row.instance) + " at tick " + std::to_string(row.tick) + ": " + row.message;
                note.source_id = core::degradation::campaign_source();
                out.diagnostics.push_back(std::move(note));
            }
            for (const auto& notice : hosted.value().ai->observer_notices) {
                out.diagnostics.push_back(notice.diagnostic);
                // Use only the existing presentation feed. Native story_notice
                // also notifies the plot engine and marks world output published.
                // Screen text reaches every seat (WST-135), so one request serves all human players.
                for (const auto& seat : hosted.value().world.snapshot->seats()) {
                    if (!seat.active || seat.kind != galactic::SeatKind::human || !seat.player) continue;
                    galactic::story::ConsumerRequest text;
                    text.consumer = galactic::story::Consumer::text; text.reward_name = "SCREEN_TEXT";
                    text.parameters = {notice.text, "15"};
                    impl.story_presentation.push_back({seat.player, std::move(text)});
                    break;
                }
            }
        }
        // WST-53: what a sub-plot script ran into (an unbound engine function, a refusal, a script error) is published
        // with the step, named by its sub-plot.
        for (const auto& row : hosted.value().story.diagnostics) {
            std::string owner = "instance " + std::to_string(row.instance);
            std::string module;
            if (impl.story_scripts) {
                const auto& entries = impl.story_scripts->entries();
                const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) { return entry.instance == row.instance; });
                if (found != entries.end()) { owner = found->subplot; module = found->module; }
            }
            core::Diagnostic note; note.code = row.code; note.message = "story script " + owner + " at tick " + std::to_string(row.tick) + ": " + row.message;
            note.severity = row.code == "EAWR-SCRIPT-0216" || row.code == "EAWR-SCRIPT-0217"
                ? core::Severity::warning : core::Severity::error;
            // The script's logical module path: the degradation ledger names the layer it came from (observation only).
            if (!module.empty()) note.logical_path = std::move(module);
            out.diagnostics.push_back(std::move(note));
        }
        // What a game-object script ran into (a module that fails to load, an unbound engine function, a script
        // error) is published with the step too; the same text from many instances is one line with a count.
        if (hosted.value().objects)
            for (auto& note : publish_object_script_diagnostics(hosted.value().objects->diagnostics))
                out.diagnostics.push_back(std::move(note));
        hosted.value().world.state_hash = hosted.value().state_hash;
        hosted.value().world.state_sha256 = impl.hasher ? std::string{} : hosted.value().state_hash.get();
        return core::Result<galactic::GalacticTick>::success(std::move(hosted).value().world);
    }();
    if (!stepped) {
        // Even a fatal internal AI/script Result must leave an error-class
        // observation; there is no successful GameTick for the live adapter.
        core::degradation::record_runtime_line(core::format_diagnostic(stepped.error()), core::degradation::campaign_source());
        impl.failure = stepped.error(); return core::Result<void>::failure(*impl.failure);
    }
    out.galaxy_work = stepped.value().work;
    out.state_sha256 = std::move(stepped.value().state_sha256);
    out.state_hash = std::move(stepped.value().state_hash);
    const auto& events = stepped.value().snapshot->events();
    std::erase_if(out.debug_announcements, [&](const auto& notice) {
        return notice.world_effect && std::any_of(events.begin(), events.end(), [&](const auto& event) {
            return event.kind == galactic::GalacticEventKind::command_rejected
                && event.producer == notice.seat && event.sequence == notice.sequence;
        });
    });
    for (const auto& event : stepped.value().snapshot->events())
        if (event.kind == galactic::GalacticEventKind::save_requested || event.kind == galactic::GalacticEventKind::save_rejected)
            out.save_events.push_back(event);
    if (impl.staged) {
        impl.conflicts.push_back({impl.tick, impl.staged->conflict});
        impl.child = std::move(impl.staged); impl.staged.reset();
        impl.refresh_system_hold();
        impl.timelines->child = ModeTimelineSnapshot{{SessionMode::battle, impl.child->conflict.id}, impl.tick + 1, 0};
        impl.timelines->child_slot = std::make_shared<Impl::ChildTimelinePublication>(Impl::ChildTimelinePublication{*impl.timelines->child, false});
        impl.child->owns_pause = impl.conflict_pause;
        if (auto noticed = impl.battle_notice(GalacticAiBattleKind::entered, impl.child->conflict); !noticed) {
            impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
        }
        // WGA-80: the battle asks about the galaxy it is entered from, not the one of the AI's last window.
        if (auto bound = impl.bind_battle_galaxy(); !bound) {
            impl.failure = bound.error(); return core::Result<void>::failure(*impl.failure);
        }
        if (impl.conflict_pause) out.conflict_events.push_back({impl.tick, galactic::GalacticEventKind::child_battle_selected,
            {}, impl.child->conflict.id, 0, impl.child->conflict.planet, galactic::GalacticRejectReason::none});
        // D11 (owner 11-23, legacy #8082) as changed by #9635: every active human seat whose faction is not in the battle stays
        // out from the first tick and may join a side or spectate until the window closes. The countdown is the room's battle
        // vote timeout in session ticks (join_timeout_ticks supplies the default of a session that has none); the deadline is
        // part of the agreed session state. The child stays at tick zero until the roles and the readiness gate are resolved.
        auto role = impl.world().begin_battle_roles(impl.child->conflict.id, impl.child->conflict.invader, impl.child->conflict.defender,
            impl.tick, impl.tick + impl.join_timeout_ticks(),
            impl.multiplayer_vote_timeout ? std::optional<std::uint64_t>{impl.tick + galactic::battle_ready_timeout_ticks} : std::nullopt);
        if (!role) { impl.failure = role.error(); return core::Result<void>::failure(*impl.failure); }
        if (auto refreshed = impl.refresh_battle_seats(); !refreshed) { impl.failure = refreshed.error(); return core::Result<void>::failure(*impl.failure); }
        impl.child->galaxy_hash = impl.galaxy_hash().value();
        out.battle = impl.child->session.world().snapshot();
        out.battle_state_hash = impl.child->world_hash;
    }
    return core::Result<void>::success();
}
core::Result<void> GameSession::apply_pending_returns(StepContext& tick_context, const sim::PartitionExecutor& executor) {
    auto& impl = *impl_;
    auto& out = tick_context.out;
    // GFD-25 / GFS-U07: explicitly selected campaign-return boundary. This does
    // not decide automatic conflict admission or add a galaxy frame service.
    while (!impl.world().pending_outcomes().empty()
        && impl.world().pending_outcomes().front().completed_tick <= impl.tick + 1) {
        if (impl.child || impl.staged) { impl.failure = fail<void>("auto-resolve return overlaps a child battle").error(); return core::Result<void>::failure(*impl.failure); }
        const auto entry = impl.world().pending_outcomes().front();
        auto application = decode_auto_resolve_outcome(entry.payload);
        if (!application || application.value().result.conflict != entry.conflict) {
            impl.failure = fail<void>("invalid recorded auto-resolve result").error(); return core::Result<void>::failure(*impl.failure);
        }
        // A directly staged outcome can have no admission. Its own facts suffice for the galaxy's battle times
        // and the land return, while the AI listener needs the full admitted conflict.
        const auto& value = application.value();
        const auto admitted = std::find_if(impl.admissions.begin(), impl.admissions.end(),
            [&](const auto& row) { return row.conflict.id == entry.conflict; });
        ConflictRecord outcome_context;
        outcome_context.id = entry.conflict; outcome_context.planet = value.planet;
        outcome_context.layer = value.land ? BattleLayer::land : BattleLayer::space;
        outcome_context.invader = value.invader; outcome_context.defender = value.defender;
        const auto& context = admitted == impl.admissions.end() ? outcome_context : admitted->conflict;
        auto committed = impl.world().commit_outcome(entry, [&](const auto&) {
            // #9365: a named hero lost in an auto-resolved battle starts his respawn the way a played battle's loss does
            // (the same resolver and return owner), before the loss commit removes him and his transport from the galaxy.
            std::vector<sim::EntityId> companions_lost;
            if (impl.hero_resolver) {
                if (admitted != impl.admissions.end()) {
                    const auto& dead = application.value().destroyed;
                    const auto defeat_hero = [&](const ConflictForce& force, const ForceResult& result, const bool unlisted) -> core::Result<void> {
                        auto defeat = impl.hero_resolver(context, force, result, *impl.world().snapshot());
                        if (!defeat) return core::Result<void>::failure(defeat.error());
                        if (!defeat.value()) return core::Result<void>::success();
                        // An unlisted casualty is only a candidate: the resolver's own named-hero data decides.
                        if (unlisted && !defeat.value()->named && !defeat.value()->structure) return core::Result<void>::success();
                        for (auto& companion : defeat.value()->companions) {
                            companion.dead = std::binary_search(dead.begin(), dead.end(), companion.id);
                            companion.deletion_pending = companion.dead;
                        }
                        auto scheduled = schedule_hero_defeat(*defeat.value(), executor);
                        if (!scheduled) return core::Result<void>::failure(scheduled.error());
                        companions_lost.insert(companions_lost.end(), scheduled.value().destroyed_companions.begin(),
                            scheduled.value().destroyed_companions.end());
                        return core::Result<void>::success();
                    };
                    for (std::size_t i = 0; i < context.forces.size() && i < application.value().result.forces.size(); ++i) {
                        if (!application.value().result.forces[i].hero_defeated) continue;
                        if (auto done = defeat_hero(context.forces[i], application.value().result.forces[i], false); !done) return done;
                    }
                    // #9668: heroes riding inside a destroyed transport or squadron are not listed forces; resolve them the same way.
                    for (const auto& lost : unlisted_casualties(*impl.world().snapshot(), dead, context.forces)) {
                        ConflictForce force{lost.id, lost.type, lost.owner, lost.parent}; force.hero = true;
                        ForceResult result; result.id = lost.id; result.disposition = ForceDisposition::destroyed; result.hero_defeated = true;
                        const auto blow = std::find_if(application.value().deaths.begin(), application.value().deaths.end(),
                            [&](const auto& row) { return row.id == lost.root; });
                        if (blow != application.value().deaths.end()) result.final_blow_player = blow->final_blow_player;
                        if (auto done = defeat_hero(force, result, true); !done) return done;
                    }
                }
            }
            auto applied = apply_auto_resolve_outcome(impl.world(), application.value(), impl.outcome_services);
            if (!applied) return applied;
            if (!companions_lost.empty()) {
                std::sort(companions_lost.begin(), companions_lost.end());
                companions_lost.erase(std::unique(companions_lost.begin(), companions_lost.end()), companions_lost.end());
                applied = impl.world().apply_battle_losses(companions_lost);
                if (!applied) return applied;
            }
            // Space automatic outcomes retain their existing application path.
            // Land shares its return writer with the tactical child dispatcher.
            if (value.land) {
                if (context.layer != outcome_context.layer || context.planet != outcome_context.planet
                    || context.invader != outcome_context.invader || context.defender != outcome_context.defender)
                    return fail<void>("land return does not match its admitted context");
                if (impl.services(context).apply) {
                    applied = impl.services(context).apply(impl.world(), context, value.result);
                    if (!applied) return applied;
                }
            }
            return impl.world().finish_native_invasion(entry.conflict, application.value().result.winner);
        }, executor);
        if (!committed) { impl.failure = committed.error(); return core::Result<void>::failure(*impl.failure); }
        if (auto noticed = impl.battle_story(value.planet, outcome_context.layer, value.result.winner,
            value.result.winner == value.invader ? value.defender : value.invader); !noticed) {
            impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
        }
        if (impl.native_ai.battle && admitted == impl.admissions.end()) {
            impl.failure = fail<void>("native AI auto-resolve return needs its admitted conflict context").error();
            return core::Result<void>::failure(*impl.failure);
        }
        if (auto noticed = impl.battle_notice(GalacticAiBattleKind::returned, context, &value.result, true); !noticed) {
            impl.failure = noticed.error(); return core::Result<void>::failure(*impl.failure);
        }
        out.result = application.value().result;
        impl.latest_auto_outcome = std::make_shared<const AutoResolveOutcomeApplication>(application.value());
        // WAR-69: an overrun battle skips the result screen.
        const auto overrun = std::find_if(impl.admissions.begin(), impl.admissions.end(), [&](const auto& admission) {
            return admission.conflict.id == entry.conflict && admission.arbitration.overrun != OverrunLoser::none;
        }) != impl.admissions.end();
        if (!overrun) {
            if (auto held = impl.hold_summary(entry.conflict, application.value().invader, application.value().defender); !held) return held;
        }
        impl.outcome_history[impl.outcome_record_index] = std::move(application).value();
        impl.outcome_record_index = (impl.outcome_record_index + 1) % impl.outcome_history.size();
    }
    return core::Result<void>::success();
}
core::Result<GameTick> GameSession::finish_step(StepContext& tick_context) {
    auto& impl = *impl_;
    auto& out = tick_context.out;
    auto& world_hash = tick_context.world_hash;
    auto& parent_mode_serviced = tick_context.parent_mode_serviced;
    auto& published_conflict_events = tick_context.published_conflict_events;
    if (impl.summary_conflict && (impl.admission || impl.staged || impl.child || !impl.waiting_admissions.empty())) {
        if (auto released = impl.release_summary(); !released) return core::Result<GameTick>::failure(released.error());
    }
    impl.world().publish_conflict_events(std::span(out.conflict_events).subspan(published_conflict_events));
    // A replay without the original script host still owes these transfers to the plots.
    if (auto told = impl.world().deliver_script_conquests(); !told)
        return core::Result<GameTick>::failure(told.error());
    // GFD-26/GFSC-18: query final active mode/pause after players and host scripts.
    // A selected child retains the parent; its transition-time timer reader is the
    // separately qualified scene/mode probe, not an assumed parent increment.
    // GFS-15/GFD-04: hosted AI/story finished; victory sees t before timer advance.
    if (parent_mode_serviced && !impl.child) if (auto served = impl.service_story(tick_context.story_start); !served) {
        impl.failure = served.error(); return core::Result<GameTick>::failure(*impl.failure);
    }
    // A battle's return (or its start) has no story service: its base loss is told now, like its battle result. No reward
    // ran in this step, so a replay compares again and nothing is journaled. Known gap: a debug-console credit grant in this
    // tick can be told at another moment in a replay, which applies it inside the world step.
    if (impl.child || !parent_mode_serviced)
        if (auto told = impl.tell_story_step_changes(impl.take_story_step_changes(tick_context.story_start)); !told) {
            impl.failure = told.error(); return core::Result<GameTick>::failure(*impl.failure);
        }
    // WST-31: a step without a story service (a battle holds the galaxy, or returns) still tells the plots of its orbit links. What
    // they trigger waits in the engine for the next service, and a save keeps it (story::Waiting).
    if (auto told = impl.world().deliver_orbit_links(); !told) {
        impl.failure = told.error(); return core::Result<GameTick>::failure(*impl.failure);
    }
    if (auto told = impl.call_scoring_notices(); !told) {
        impl.failure = told.error(); return core::Result<GameTick>::failure(*impl.failure);
    }
    {
        // #8524: the victory tail and the frame timer both republish; the first publication is never read, so the pair
        // costs one snapshot build, made when the batch ends (or on the first read, whichever comes first).
        struct FrameBatch {
            galactic::GalacticSession& world; bool open{true};
            explicit FrameBatch(galactic::GalacticSession& value) noexcept : world(value) { world.begin_snapshot_batch(); }
            void finish() { if (open) { open = false; world.end_snapshot_batch(); } }
            ~FrameBatch() { if (open) { try { world.end_snapshot_batch(); } catch (...) {} } }
        } frame_batch(impl.world());
        if (parent_mode_serviced && !impl.child && impl.world().victory()) impl.world().finish_victory_frame();
        if (parent_mode_serviced && (impl.conflict_services || impl.world().victory()) && !impl.child) impl.world().finish_conflict_frame_timer();
        frame_batch.finish();
    }
    if (tick_context.tick_scope_open) { tick_context.tick_scope_open = false; impl.world().end_tick_scope(impl.executor); }
    // #13520: seats that stay out of a battle can change its paused galaxy (#9283). A machine that loads the save of this tick (a player
    // who comes back) binds the galaxy of that save, so every machine binds it now: the accepted save is the tick they all agree on.
    if (impl.child && std::any_of(out.save_events.begin(), out.save_events.end(),
            [](const auto& event) { return event.kind == galactic::GalacticEventKind::save_requested; }))
        if (auto bound = impl.bind_battle_galaxy(); !bound) {
            impl.failure = bound.error(); return core::Result<GameTick>::failure(*impl.failure);
        }
    ++impl.tick; out.completed_tick = impl.tick; out.galaxy = impl.world().snapshot();
    // The tick carries canonical human publications; the platform selects the requested seat.
    if (out.galaxy->observer()) for (const auto player : out.galaxy->observer()->human_observers) {
        auto rows = galactic::local_hero_returns(impl.return_state.heroes, player);
        out.hero_returns.insert(out.hero_returns.end(), rows.begin(), rows.end());
    }
    gc_profile::Scope profile_scope(gc_profile::Phase::frame_end_hash_wall);
    // #8432: a battle that began during this tick's step hashes as usual.
    const bool hash_skipped = tick_context.hash_skipped && !impl.child;
    if (impl.child) out.battle_seats = impl.child->conflict.seats;
    if (impl.child) {
        const auto& galaxy = impl.child->galaxy_hash;
        world_hash = impl.child->world_hash;
        auto native = impl.native_hash();
        if (!native) { impl.failure = native.error(); return core::Result<GameTick>::failure(*impl.failure); }
        if (impl.hasher) {
            out.state_sha256.clear();
            out.state_hash = impl.hasher->derive(world_hash, [galaxy, script = impl.child->script_hash, context = impl.child_context_hash(), ai = native.value()](const std::string& world) {
                return Impl::with_native(combined_hash(galaxy, world, script, context), ai);
            });
        } else {
            out.state_sha256 = Impl::with_native(combined_hash(galaxy, world_hash.get(), impl.child->script_hash, impl.child_context_hash()), native.value());
            out.state_hash = sim::StateHash(out.state_sha256);
        }
    } else if (hash_skipped) {
        // #8432: nothing hashes this tick; the world and the scripts skipped theirs, so there is nothing to compose either.
        out.state_sha256.clear(); out.state_hash = sim::StateHash{};
    } else if (out.mode == SessionMode::battle || impl.conflict_services || impl.world().victory() || impl.admission || !impl.waiting_admissions.empty() || impl.conflict_pause || out.result || impl.return_state != TacticalReturnState{}) {
        auto digest = impl.base_hash(true);
        if (digest) {
            auto native = impl.native_hash();
            if (!native) digest = native;
            else digest = core::Result<std::string>::success(Impl::with_native(digest.value(), native.value()));
        }
        if (!digest) { impl.failure = digest.error(); return core::Result<GameTick>::failure(*impl.failure); }
        out.state_sha256 = digest.value(); out.state_hash = sim::StateHash(out.state_sha256);
    } else if (impl.native_ai.state) {
        // Preserve the world's section cache and the bridge's already composed
        // Lua hash. Native ownership alone must not force a whole-world rehash.
        auto native = impl.native_hash();
        if (!native) { impl.failure = native.error(); return core::Result<GameTick>::failure(*impl.failure); }
        if (impl.hasher) {
            out.state_sha256.clear();
            out.state_hash = impl.hasher->derive(out.state_hash, [ai = std::move(native).value()](const std::string& base) {
                return Impl::with_native(base, ai);
            });
        } else {
            out.state_sha256 = Impl::with_native(out.state_hash.get(), native.value());
            out.state_hash = sim::StateHash(out.state_sha256);
        }
    }
    if (impl.story_engine && !hash_skipped) { // #683: the plot state joins the session digest (domain eawr-game-story-v1)
        const auto story = impl.story_engine->digest();
        if (impl.hasher) out.state_hash = impl.hasher->derive(out.state_hash, [story](const std::string& base) { return Impl::with_story(base, story); });
        else { out.state_sha256 = Impl::with_story(out.state_hash.get(), story); out.state_hash = sim::StateHash(out.state_sha256); }
    }
    // Capture the scalar inputs by value for asynchronous hashing. No reader
    // can accidentally hash the next completed publication.
    if (impl.interactive_seat.value && !hash_skipped) {
        const auto observer = impl.interactive_seat;
        const auto conflict = impl.summary_conflict;
        if (impl.hasher) out.state_hash = impl.hasher->derive(out.state_hash, [observer, conflict](const std::string& base) {
            return Impl::with_summary(base, observer, conflict);
        });
        else { out.state_sha256 = Impl::with_summary(out.state_hash.get(), observer, conflict); out.state_hash = sim::StateHash(out.state_sha256); }
    }
    const auto publication = *impl.timelines;
    const bool ai_sync = bool(impl.native_ai.state);
    if (hash_skipped) {
        // #8432: no per-tick hash on this tick (see above).
    } else if (impl.hasher) {
        out.state_sha256.clear();
        out.state_hash = impl.hasher->derive(out.state_hash, [publication, ai_sync](const std::string& base) { return Impl::with_timeline(base, publication, ai_sync); });
    } else {
        out.state_sha256 = Impl::with_timeline(out.state_hash.get(), publication, ai_sync);
        out.state_hash = sim::StateHash(out.state_sha256);
    }
    out.story_notices = std::move(impl.story_notices);
    out.story_triggers = std::move(impl.story_triggers);
    out.story_presentation = std::move(impl.story_presentation);
    impl.story_presentation.clear();
    out.particle_attaches = std::exchange(impl.particle_attaches, {});
    out.campaign_switch = std::exchange(impl.campaign_switch_fresh, std::nullopt); // WST-95: published with the tick that recorded it
    for (auto& warning : std::exchange(impl.script_warnings, {})) { // a refused LOAD_CAMPAIGN reward, once per reason
        core::Diagnostic line; line.code = std::string(campaign_switch_warning_code); line.severity = core::Severity::warning;
        line.message = std::move(warning);
        out.diagnostics.push_back(std::move(line));
    }
    for (auto& note : std::exchange(impl.story_notes, {})) { // the plot loader's report, once (WST-02/04)
        core::Diagnostic line; line.code = "EAWR-STORY-0001"; line.severity = core::Severity::info; line.message = "story: " + std::move(note);
        out.diagnostics.push_back(std::move(line));
    }
    for (auto& note : std::exchange(impl.entry_infos, {})) { // the AI slots' difficulty at entry (#8171)
        core::Diagnostic line; line.code = "EAWR-ENTRY-0002"; line.severity = core::Severity::info; line.message = "space entry: " + std::move(note);
        out.diagnostics.push_back(std::move(line));
    }
    for (auto& note : std::exchange(impl.hero_notes, {})) { // #10031: hero respawn decisions
        core::Diagnostic line; line.code = "EAWR-HERO-0001"; line.severity = core::Severity::info; line.message = std::move(note);
        out.diagnostics.push_back(std::move(line));
    }
    for (auto& line : std::exchange(impl.load_diagnostics, {})) out.diagnostics.push_back(std::move(line)); // #10670
    for (auto& note : std::exchange(impl.return_notes, {})) { // a kept reinforcement the galaxy could not place (TL-20)
        core::Diagnostic line; line.code = "EAWR-RETURN-0001"; line.severity = core::Severity::warning; line.message = "battle return: " + std::move(note);
        out.diagnostics.push_back(std::move(line));
    }
    for (auto& note : std::exchange(impl.entry_notes, {})) { // a passenger left out of a space entry (#4563)
        core::Diagnostic line; line.code = "EAWR-ENTRY-0001"; line.severity = core::Severity::warning; line.message = "space entry: " + std::move(note);
        out.diagnostics.push_back(std::move(line));
    }
    // Solo saves schedule the history boundary here. Multiplayer waits for the
    // all-peer canonical capture commitment; disk success never decides that base.
    if (!impl.world().multiplayer() && std::any_of(out.save_events.begin(), out.save_events.end(),
        [](const auto& event) { return event.kind == galactic::GalacticEventKind::save_requested; })) {
        if (auto boundary = history_frontier()) impl.scheduled_base = std::move(boundary).value();
    }
    return core::Result<GameTick>::success(std::move(out));
}

core::Result<GameTick> GameSession::step(const sim::PartitionExecutor& executor) {
    try {
    auto& impl = *impl_;
    gc_profile::Scope game_step_scope(gc_profile::Phase::tick_game_step);
    if (impl.failure) return core::Result<GameTick>::failure(*impl.failure);
    if (impl.tick >= galactic::galactic_max_ticks)
        return fail<GameTick>("session tick limit reached", galactic::diagnostic_codes::simulation_complete);
    impl.rebase_history();
    impl.executor = &executor; // rewards of the plot engine apply inside this step (#683)
    const struct ExecutorScope {
        GameSession::Impl& owner;
        ~ExecutorScope() { owner.story_step = nullptr; owner.executor = nullptr; owner.world().mark_repeated_step(false); owner.story_step_journal.clear(); }
    } executor_scope{impl};
    StepContext context; context.out.mode = mode();
    // #8524: publications inside the step leave out the presented columns; finish_step publishes the one full snapshot.
    impl.world().begin_tick_scope(); context.tick_scope_open = true;
    const struct TickScopeGuard {
        GameSession::Impl& owner; const StepContext& context; const sim::PartitionExecutor& executor;
        ~TickScopeGuard() { if (context.tick_scope_open) try { owner.world().end_tick_scope(&executor); } catch (...) {} }
    } tick_scope_guard{impl, context, executor};
    context.agreed_child_pacing = impl.world().multiplayer();
    impl.story_notices.clear();
    if (auto applied = apply_restore_prologue(); !applied) return core::Result<GameTick>::failure(applied.error());
    if (const auto entry = impl.replay_conflicts.find(impl.tick); entry != impl.replay_conflicts.end()) {
        if (auto allowed = impl.tactical_selection(entry->second, true, true); !allowed) {
            impl.failure = allowed.error(); return core::Result<GameTick>::failure(*impl.failure);
        }
        if (!impl.services(entry->second).content) {
            impl.failure = fail<void>("tactical content provider is unavailable").error();
            return core::Result<GameTick>::failure(*impl.failure);
        }
        auto content = impl.services(entry->second).content(entry->second);
        if (!content) { impl.failure = content.error(); return core::Result<GameTick>::failure(*impl.failure); }
        auto staged = stage_battle(entry->second, content.value());
        if (!staged) { impl.failure = staged.error(); return core::Result<GameTick>::failure(*impl.failure); }
        impl.replay_conflicts.erase(entry);
    }
    context.story_start = impl.story_step_start();
    impl.story_step = &context.story_start;
    {
        const gc_profile::Scope scope(gc_profile::Phase::tick_process_commands);
        if (auto processed = process_session_commands(context, executor); !processed)
            return core::Result<GameTick>::failure(processed.error());
        if (auto ended = impl.end_unwatched_story_movie(); !ended) {
            impl.failure = ended.error(); return core::Result<GameTick>::failure(*impl.failure);
        }
    }
    {
        const gc_profile::Scope scope(gc_profile::Phase::tick_step_world);
        if (impl.child) {
            if (auto stepped = step_child(context, executor); !stepped)
                return core::Result<GameTick>::failure(stepped.error());
        } else {
            if (auto stepped = step_galaxy(context, executor); !stepped)
                return core::Result<GameTick>::failure(stepped.error());
        }
    }
    {
        const gc_profile::Scope scope(gc_profile::Phase::tick_apply_returns);
        if (auto returned = apply_pending_returns(context, executor); !returned)
            return core::Result<GameTick>::failure(returned.error());
    }
    const gc_profile::Scope finish_scope(gc_profile::Phase::tick_finish_step);
    return finish_step(context);
    } catch (const std::exception& error) {
        auto failed = fail<GameTick>("game session service threw: " + std::string(error.what()), galactic::diagnostic_codes::worker_failure);
        impl_->failure = failed.error();
        return failed;
    } catch (...) {
        auto failed = fail<GameTick>("game session service threw", galactic::diagnostic_codes::worker_failure);
        impl_->failure = failed.error();
        return failed;
    }
}
namespace {
// #7869: a command of a seat the session does not have yet is valid only once the recording admits that seat (a SeatAdmit
// of the load prologue at or before the command's tick). The replay validator sees the commands and the setup only; the
// seat table and the prologue are here.
core::Result<void> commands_follow_admissions(const std::span<const galactic::GameCommand> commands,
    const std::span<const galactic::GameCommand> prologue, const std::function<bool(sim::SeatId)>& exists) {
    for (const auto& command : commands) {
        if (exists(command.key.seat)) continue;
        const bool admitted = std::any_of(prologue.begin(), prologue.end(), [&](const auto& fixup) {
            return fixup.key.seat == command.key.seat && std::holds_alternative<galactic::SeatAdmit>(fixup.payload)
                && fixup.key.tick <= command.key.tick; });
        if (!admitted)
            return fail<void>("a command of a seat comes before the seat's admission", galactic::diagnostic_codes::replay_command);
    }
    return core::Result<void>::success();
}
} // namespace
core::Result<GameSession> GameSession::from_recording(const GameRecording& recording,
    ContentResolver content, ScriptFactory scripts, ScriptRequirement requirement) {
    return from_recording(recording, std::move(content), std::move(scripts), requirement, {});
}
core::Result<GameSession> GameSession::from_recording(const GameRecording& recording,
    ContentResolver content, ScriptFactory scripts, ScriptRequirement requirement, LayerInstaller install_layers) {
    auto created = from_checkpoint_recording(recording, std::move(content), std::move(scripts), requirement);
    if (!created) return created;
    // #4546: land (and any other dispatcher-registered) layers rebuild through install_conflict_layer, so a recorded
    // land child is entered by the same per-layer content, scripts, configurator and result consumers as live play.
    if (install_layers) {
        if (auto installed = install_layers(created.value()); !installed)
            return core::Result<GameSession>::failure(installed.error());
    }
    const auto* inputs = created.value().auto_resolver_inputs();
    if (auto checked = created.value().check_replay_rules(recording.commands,
            inputs ? auto_resolver_file_fingerprint(*inputs) : 0); !checked)
        return core::Result<GameSession>::failure(checked.error());
    return created;
}
core::Result<GameSession> GameSession::from_checkpoint_recording(const GameRecording& recording,
    ContentResolver content, ScriptFactory scripts, ScriptRequirement requirement) {
    if (auto valid = galactic::validate_replay(recording.commands); !valid) return core::Result<GameSession>::failure(valid.error());
    auto created = create(recording.commands.setup);
    if (!created) return created;
    auto& impl = *created.value().impl_;
    // A recording from the start of the game has every seat in its setup or in its own prologue; a bounded one (a base) may
    // hold seats its dropped prologue admitted earlier, and the session refuses a command of a seat that does not exist.
    if (recording.base.at.tick == 0)
        if (auto followed = commands_follow_admissions(recording.commands.commands, recording.load_fixups,
                [&](const sim::SeatId id) { return impl.seat(id) != nullptr; }); !followed)
            return core::Result<GameSession>::failure(followed.error());
    if (recording.multiplayer_vote_timeout) {
        if (auto configured = created.value().configure_multiplayer_votes(*recording.multiplayer_vote_timeout); !configured)
            return core::Result<GameSession>::failure(configured.error());
    }
    // A bounded recording starts at its base (#4058): numbered from 1 within the window, after the dropped journal.
    if (recording.base.at.tick > recording.commands.final_tick_count
        || std::any_of(recording.commands.commands.begin(), recording.commands.commands.end(),
            [&](const auto& command) { return command.key.tick < recording.base.at.tick; }))
        return fail<GameSession>("recorded history starts before its base boundary");
    if (auto staged = impl.world().stage_native_replay(recording.commands.native_effects, recording.commands.final_tick_count,
        recording.base.native_dropped, recording.commands.native_authors); !staged)
        return core::Result<GameSession>::failure(staged.error());
    impl.history = recording.base;
    impl.conflict_services = recording.conflict_services || !recording.admissions.empty();
    std::set<sim::EntityId> ids;
    std::optional<std::uint64_t> previous;
    for (const auto& entry : recording.conflicts) {
        if (!content || entry.entry_tick >= recording.commands.final_tick_count
            || (previous && entry.entry_tick <= *previous) || entry.conflict.id == 0 || !ids.insert(entry.conflict.id).second)
            return fail<GameSession>("recorded conflicts need a resolver, unique IDs and increasing in-range ticks");
        previous = entry.entry_tick;
        impl.replay_conflicts.emplace(entry.entry_tick, entry.conflict);
    }
    previous.reset();
    std::set<sim::EntityId> admitted;
    for (const auto& entry : recording.admissions) {
        if (!content || entry.entry_tick >= recording.commands.final_tick_count
            || (previous && entry.entry_tick < *previous) || !entry.conflict.id
            || !admitted.insert(entry.conflict.id).second
            || static_cast<std::uint8_t>(entry.arbitration.route) > static_cast<std::uint8_t>(ConflictRoute::tactical)
            || static_cast<std::uint8_t>(entry.arbitration.overrun) > static_cast<std::uint8_t>(OverrunLoser::invader))
            return fail<GameSession>("invalid recorded conflict admission");
        previous = entry.entry_tick;
        ids.insert(entry.conflict.id);
        impl.replay_admissions.emplace(entry.entry_tick, entry);
    }
    // Selected children are recreated by their recorded choice, not by a second entry.
    std::erase_if(impl.replay_conflicts, [&](const auto& row) {
        if (!admitted.contains(row.second.id)) return false;
        impl.replay_selected.emplace(row.second.id, RecordedConflict{row.first, row.second}); return true;
    });
    impl.world().enable_conflict_requests(impl.conflict_services);
    for (const auto& command : recording.commands.commands) {
        if (const auto* tactical_input = std::get_if<galactic::TacticalLayerCommand>(&command.payload);
            tactical_input && !ids.contains(tactical_input->conflict))
            return fail<GameSession>("recorded tactical command names an absent conflict entry");
        impl.pending.emplace(command.key, command);
        impl.last.insert_or_assign(command.key.seat, std::pair{command.key.tick, command.key.sequence});
    }
    auto& space = impl.layer(BattleLayer::space).services;
    space.content = std::move(content); space.scripts = std::move(scripts);
    space.script_requirement = requirement;
    for (const auto& fixup : recording.load_fixups) {
        // A SeatAdmit names a seat that does not exist until it is applied; its own verdict is taken then.
        const bool admission = std::holds_alternative<galactic::SeatAdmit>(fixup.payload);
        if ((!admission && !std::holds_alternative<galactic::PostLoadFixup>(fixup.payload) && !std::holds_alternative<galactic::SeatRejoin>(fixup.payload)
            && !std::holds_alternative<galactic::SeatLeave>(fixup.payload))
            || fixup.key.tick > recording.commands.final_tick_count
            || (impl.seat(fixup.key.seat) == nullptr) != admission
            || galactic::decode_payload(galactic::CommandLayer::session, galactic::opcode_of(fixup.payload),
                galactic::encode_payload(fixup.payload)) != std::optional(fixup.payload)
            || (!impl.replay_fixups.empty() && fixup.key.tick < impl.replay_fixups.rbegin()->first))
            return fail<GameSession>("invalid load prologue");
        impl.replay_fixups.emplace(fixup.key.tick, fixup);
    }
    return created;
}
core::Result<std::vector<std::uint8_t>> GameSession::save_checkpoint_state(galactic::OfferPool* const pool) const {
    using namespace galactic::checkpoint_detail;
    try {
        if (impl_->failure || impl_->restoring_child) throw Invalid("game is not at a healthy save barrier");
        if (!impl_->script_landings.empty()) throw Invalid("a replayed landing waits for the next galactic script service");
        if (impl_->world().script_conquests_pending()) throw Invalid("a replayed conquest waits for the next galactic script service");
        auto world = impl_->world().save_checkpoint_state(pool);
        if (!world) return core::Result<std::vector<std::uint8_t>>::failure(world.error());
        const auto child = [](auto& owner) -> std::optional<ChildOwner> {
            if (!owner) return {};
            auto state = owner->session.world().save_checkpoint_state();
            auto scripts = owner->session.save_scripts();
            if (!state) throw Invalid(state.error().message);
            if (!scripts) throw Invalid(scripts.error().message);
            return ChildOwner{owner->conflict, std::move(state).value(), std::move(scripts).value(),
                owner->session.record(), owner->sequences, owner->killers, owner->owns_pause, owner->controller_inputs,
                owner->story_reinforcements};
        };
        Writer out; out(std::uint32_t{9}, world.value()); checkpoint_game_owner(out, *impl_);
        out(child(impl_->child), child(impl_->staged));
        std::optional<std::vector<std::uint8_t>> resolver;
        if (auto_resolve_needs_service() && impl_->auto_state_writer) {
            auto saved = impl_->auto_state_writer();
            if (!saved) throw Invalid(saved.error().message);
            resolver = std::move(saved).value();
        } else if (const auto progress = auto_resolve_progress(); progress && progress->initiated) {
            throw Invalid("stateful auto-resolve needs checkpoint services");
        }
        out(resolver);
        // #683, WST-60..62: the plot engine's triggered state and flag table (the plots are rebuilt from data).
        std::optional<galactic::story::State> story;
        if (impl_->story_engine) story = impl_->story_engine->state();
        out(story);
        // WST-58: the holocron goals follow the plot state; outside the state digest (see Impl::story_goals).
        std::vector<galactic::story::OwnerGoals> goals;
        for (const auto& [owner, held] : impl_->story_goals) goals.push_back({owner, held.state()});
        out(goals);
        // Owner format 8: the Lua edits (WST-56), TRIGGER_AI flags, event counters (WST-32/34/35) and the speech queue
        // (WST-110) are fields of the story state above. After the goals, only when there are any: the rewards and script calls that
        // wait for the next story service (a battle holds the galaxy, or has just returned).
        const auto waiting = impl_->story_engine ? impl_->story_engine->waiting() : galactic::story::Waiting{};
        // Only modern results and solo changes need the extension. Keep the eight history slots in ring order.
        const bool records = std::any_of(impl_->outcome_history.begin(), impl_->outcome_history.end(),
            [](const auto& row) { return row && row->solver_record; });
        // A room on the modern rules also saves where the ring stands once the original has settled a battle there (land, a fallback).
        // A returning player would otherwise start the ring over, and its later saves would differ from everyone else's.
        const bool ring_moved = impl_->outcome_record_index && impl_->world().multiplayer()
            && impl_->world().setup().auto_resolve_selection.solver == galactic::AutoResolveSolverId::modern;
        const bool extended = records || ring_moved || impl_->solver_override;
        if (!waiting.empty() || extended) out(waiting);
        if (extended) {
            out(std::uint8_t{2}, impl_->solver_override, impl_->pinned_rules);
            out(static_cast<std::uint8_t>(impl_->outcome_record_index));
            for (const auto& row : impl_->outcome_history) {
                std::vector<std::uint8_t> payload;
                if (row && row->solver_record) {
                    auto encoded = encode_auto_resolve_outcome(*row);
                    if (!encoded) throw Invalid("invalid modern battle history");
                    payload = std::move(encoded).value();
                }
                out(payload);
            }
        }
        return core::Result<std::vector<std::uint8_t>>::success(std::move(out.bytes));
    } catch (const Invalid& error) { return fail<std::vector<std::uint8_t>>(error.what()); }
}

core::Result<void> GameSession::load_checkpoint_state(std::span<const std::uint8_t> bytes, galactic::OfferPool* const pool) {
    using namespace galactic::checkpoint_detail;
    try {
        if (impl_->tick || impl_->failure || impl_->scripts || impl_->child || impl_->staged)
            throw Invalid("direct restore requires a fresh private game");
        Reader in(bytes); std::vector<std::uint8_t> world;
        std::uint32_t version{}; in(version);
        if (version != 9)
            throw Invalid("unsupported campaign owner format " + std::to_string(version) + " (expected 9; saves from older builds are refused)");
        in(world);
        if (auto restored = impl_->world().load_checkpoint_state(world, pool); !restored) return restored;
        const auto recorded_base = impl_->history;
        const auto recorded_vote_timeout = impl_->multiplayer_vote_timeout;
        checkpoint_game_owner(in, *impl_);
        {
            const auto canonical = [](const RecordedAdmission& row) {
                return static_cast<std::uint8_t>(row.arbitration.overrun) <= static_cast<std::uint8_t>(OverrunLoser::invader);
            };
            if ((impl_->admission && !canonical(*impl_->admission))
                || !std::all_of(impl_->queued_admissions.begin(), impl_->queued_admissions.end(), canonical)
                || !std::all_of(impl_->waiting_admissions.begin(), impl_->waiting_admissions.end(), canonical)
                || !std::all_of(impl_->admissions.begin(), impl_->admissions.end(), canonical))
                throw Invalid("noncanonical saved overrun loser");
        }
        if (auto cursors = retain_network_producer_sequences(impl_->network_producer_sequences); !cursors)
            throw Invalid(cursors.error().message);
        if (impl_->network_resume_state.size() > 64U * 1024U) throw Invalid("network resume state exceeds its roster budget");
        if (impl_->world().multiplayer() && impl_->interactive_seat.value)
            throw Invalid("multiplayer interactive observer must be canonical zero");
        impl_->refresh_system_hold();
        if (impl_->multiplayer_vote_timeout != recorded_vote_timeout)
            throw Invalid("owner vote timeout differs from its recording");
        if (impl_->multiplayer_vote_timeout && (!impl_->world().multiplayer() || !impl_->vote_progress
            || *impl_->multiplayer_vote_timeout >= galactic::galactic_max_ticks
            || (impl_->vote_started && (!impl_->admission || !impl_->conflict_pause || *impl_->vote_started > impl_->tick))))
            throw Invalid("invalid multiplayer vote owner or missing vote service");
        // The recording's window and the owner's counters must agree on where the dropped history ended.
        if (impl_->history != recorded_base || impl_->history.native_dropped != impl_->world().native_dropped())
            throw Invalid("owner history base differs from the recording it restores");
        std::optional<ChildOwner> child, staged; in(child, staged);
        std::optional<std::vector<std::uint8_t>> resolver; in(resolver);
        std::optional<galactic::story::State> story; in(story);
        if (story.has_value() != impl_->story_engine.has_value())
            throw Invalid("saved story plots differ from the loaded campaign");
        std::vector<galactic::story::OwnerGoals> goals; in(goals);
        for (auto& row : goals) {
            if (impl_->story_goals.contains(row.owner)) throw Invalid("saved story goals repeat an owner");
            try { impl_->story_goals.emplace(row.owner, galactic::story::Goals(row.owner, std::move(row.state))); }
            catch (const std::invalid_argument& error) { throw Invalid(error.what()); }
            // #236 PR B: a loaded game republishes the restored objective list to the HUD (local presentation, never saved):
            // the HUD mirrors the published events and has seen none of the earlier ones.
            const auto& restored = impl_->story_goals.at(row.owner).state();
            for (const auto& objective : restored.objectives)
                impl_->story_presentation.push_back({row.owner, galactic::story::ObjectiveChanged{
                    galactic::story::ObjectiveAction::add, objective.text_id, objective, restored.objectives_visible}});
            if (!restored.objectives_visible)
                impl_->story_presentation.push_back({row.owner, galactic::story::ObjectiveChanged{
                    galactic::story::ObjectiveAction::display, {}, std::nullopt, false}});
            // The goal list likewise (legacy #6681): oldest first, so each insertion at the head restores the saved order.
            // Goal rows only, never a summary request: a load does not pop the summary open.
            for (auto at = restored.goals.rbegin(); at != restored.goals.rend(); ++at)
                impl_->story_presentation.push_back({row.owner, galactic::story::GoalChanged{at->tag, *at}});
        }
        if (!story && (impl_->pending_story_battle || impl_->pending_battle_end || impl_->pending_land_mission))
            throw Invalid("saved story mission state without story plots");
        galactic::story::Waiting waiting;
        if (in.remaining()) {
            in(waiting);
            if ((!story && !waiting.empty()) || (waiting.empty() && !in.remaining()))
                throw Invalid("saved waiting story rewards without a story or a reward");
        }
        impl_->solver_override.reset();
        impl_->pinned_rules.clear();
        clear_auto_resolve_history();
        if (in.remaining()) {
            std::uint8_t format{}, next{};
            in(format);
            if (format != 2) throw Invalid("unsupported saved auto-resolve history version");
            in(impl_->solver_override, impl_->pinned_rules, next);
            if (next >= impl_->outcome_history.size()
                || (impl_->solver_override && (impl_->world().multiplayer()
                    || !galactic::auto_resolve_selection_refusal(*impl_->solver_override).empty()))
                || (!impl_->pinned_rules.empty() && !impl_->solver_override)
                || std::any_of(impl_->pinned_rules.begin(), impl_->pinned_rules.end(), [](const auto& row) {
                    return !row.first || !galactic::auto_resolve_selection_refusal(row.second).empty();
                }))
                throw Invalid("invalid saved auto-resolve choice");
            impl_->outcome_record_index = next;
            for (auto& row : impl_->outcome_history) {
                std::vector<std::uint8_t> payload;
                in(payload);
                if (payload.empty()) continue;
                auto decoded = decode_auto_resolve_outcome(payload);
                if (!decoded || !decoded.value().solver_record) throw Invalid("invalid saved modern result");
                row = std::move(decoded).value();
            }
            const auto& last = impl_->outcome_history[(next + impl_->outcome_history.size() - 1) % impl_->outcome_history.size()];
            if (last) impl_->latest_auto_outcome = std::make_shared<const AutoResolveOutcomeApplication>(*last);
        }
        if (story) if (auto restored = impl_->story_engine->restore(std::move(*story), std::move(waiting)); !restored) return restored;
        if (in.remaining() || impl_->tick > galactic::galactic_max_ticks || impl_->world().completed_tick() > impl_->tick
            || (!child && impl_->world().completed_tick() != impl_->tick)
            || child.has_value() != impl_->timelines->child.has_value())
            throw Invalid("inconsistent direct game barrier");
        const auto valid_timeline = [&](const ModeTimelineSnapshot& row, SessionMode mode) {
            return row.mode.mode == mode && row.completed_tick <= impl_->tick && row.value >= 0 // #10793: mods pass 5
                && (mode == SessionMode::galaxy ? row.mode.conflict == 0 : row.mode.conflict != 0);
        };
        if (!valid_timeline(impl_->timelines->galaxy, SessionMode::galaxy)
            || (impl_->timelines->historical && !valid_timeline(*impl_->timelines->historical, SessionMode::battle))
            || (impl_->timelines->child && (!valid_timeline(*impl_->timelines->child, SessionMode::battle)
                || impl_->timelines->child->mode.conflict != child->conflict.id)))
            throw Invalid("invalid direct mode timeline");
        impl_->world().enable_conflict_requests(impl_->conflict_services);
        impl_->timelines->child_slot = impl_->timelines->child
            ? std::make_shared<Impl::ChildTimelinePublication>(Impl::ChildTimelinePublication{*impl_->timelines->child, false}) : nullptr;
        impl_->timelines->historical_slot = impl_->timelines->historical
            ? std::make_shared<Impl::ChildTimelinePublication>(Impl::ChildTimelinePublication{*impl_->timelines->historical, true}) : nullptr;
        const auto restore_child = [&](std::optional<ChildOwner>& saved, std::optional<Impl::Child>& owner) -> core::Result<void> {
            if (!saved) return core::Result<void>::success();
            if (auto allowed = impl_->tactical_selection(saved->conflict, true, true); !allowed)
                return core::Result<void>::failure(allowed.error());
            if (!impl_->services(saved->conflict).content || saved->log.setup != saved->conflict.tactical
                || (owner.has_value()) || saved->scripts.completed_tick > impl_->tick)
                return fail<void>("inconsistent direct child barrier");
            // Parent cursors count attempted envelopes, including refusals. Script
            // keys in the child log use another cursor, and current seat roles need
            // not be their historical roles. Bound the total by recorded attempts.
            std::uint64_t attempts{};
            if (const auto dropped = impl_->history.child_attempts.find(saved->conflict.id); dropped != impl_->history.child_attempts.end())
                attempts = dropped->second;
            for (const auto& command : impl_->executed)
                if ((std::get_if<galactic::TacticalLayerCommand>(&command.payload)
                    && std::get<galactic::TacticalLayerCommand>(command.payload).conflict == saved->conflict.id)
                    || (saved->conflict.tactical.controllers && (std::holds_alternative<galactic::SeatLeave>(command.payload)
                        || std::holds_alternative<galactic::SeatRejoin>(command.payload)))) ++attempts;
            // #10670: a seat that left or came back at a load barrier has its boundary's outer command in the load prologue.
            const auto seat_change = [](const galactic::GameCommand& command) {
                return std::holds_alternative<galactic::SeatLeave>(command.payload)
                    || std::holds_alternative<galactic::SeatRejoin>(command.payload);
            };
            if (saved->conflict.tactical.controllers)
                attempts += static_cast<std::uint64_t>(std::count_if(impl_->load_fixups.begin(), impl_->load_fixups.end(), seat_change));
            for (const auto& [player, sequence] : saved->sequences) {
                if (std::none_of(saved->log.setup.players.begin(), saved->log.setup.players.end(),
                    [&](const auto& row) { return row.player_id == player; }) || sequence == 0 || sequence > attempts)
                    return fail<void>("child command cursors differ from recording");
                attempts -= sequence;
            }
            for (const auto& [id, killer] : saved->killers)
                if (id == 0 || (killer != 0 && !tactical::is_leave_marker(killer) && std::none_of(saved->log.setup.players.begin(), saved->log.setup.players.end(),
                    [&](const auto& row) { return row.player_id == killer; })))
                    return fail<void>("invalid child death attribution");
            auto content = impl_->services(saved->conflict).content(saved->conflict);
            if (!content) return core::Result<void>::failure(content.error());
            auto child_world = tactical::TacticalSession::from_replay(saved->log, content.value());
            if (!child_world) return core::Result<void>::failure(child_world.error());
            if (auto loaded = child_world.value().load_checkpoint_state(saved->state); !loaded) return loaded;
            if (&owner == &impl_->child) {
                const auto entry = std::find_if(impl_->conflicts.begin(), impl_->conflicts.end(),
                    [&](const auto& row) { return row.conflict.id == saved->conflict.id; });
                // Save-only/paused service may lag the parent, but cannot precede
                // the selected child's birth barrier or its completed local work.
                if (entry == impl_->conflicts.end() || entry->entry_tick >= impl_->tick || !impl_->timelines->child
                    || impl_->timelines->child->completed_tick < entry->entry_tick + 1
                    || impl_->timelines->child->completed_tick < child_world.value().completed_tick()
                    || impl_->timelines->child->completed_tick > impl_->tick)
                    return fail<void>("WGA-378: invalid saved child timeline tick");
            }
            auto schedulers = impl_->scripts_for(saved->conflict);
            if (!schedulers) return core::Result<void>::failure(schedulers.error());
            auto hosted = authoritative::ScriptedTacticalSession::restore(std::move(child_world).value(), std::move(schedulers).value(), saved->scripts);
            if (!hosted) return core::Result<void>::failure(hosted.error());
            if (impl_->services(saved->conflict).configure) if (auto configured = impl_->services(saved->conflict).configure(hosted.value()); !configured) return configured;
            hosted.value().set_state_hasher(impl_->hasher); hosted.value().set_authoritative_hash(true);
            hosted.value().set_shared_mode_service([context = impl_.get()] { return context->update_child_timeline(); });
            auto scripts = hosted.value().script_state_hash();
            auto conflict = conflict_hash(saved->conflict);
            auto galaxy = impl_->galaxy_hash();
            if (!scripts) return core::Result<void>::failure(scripts.error());
            if (!conflict) return core::Result<void>::failure(conflict.error());
            if (!galaxy) return core::Result<void>::failure(galaxy.error());
            const auto hash = sim::StateHash(hosted.value().world().state_sha256());
            owner.emplace(Impl::Child{.conflict = std::move(saved->conflict), .session = std::move(hosted).value(),
                .sequences = std::move(saved->sequences), .killers = std::move(saved->killers),
                .galaxy_hash = std::move(galaxy).value(), .script_hash = std::move(scripts).value(),
                .conflict_hash = std::move(conflict).value(), .world_hash = hash, .controller_inputs = {},
                .reported_script_faults = {}, .story_reinforcements = {}, .reinforcement_scan = 0, .reinforcements_seen = 0});
            owner->owns_pause = saved->owns_pause;
            owner->controller_inputs = std::move(saved->controller_inputs);
            if (!reinforcement_rows_match(owner->session.world().executed_commands(), saved->story_reinforcements))
                return fail<void>("saved story reinforcements differ from the battle's recording");
            owner->story_reinforcements = std::move(saved->story_reinforcements);
            galactic::CommandOrderKey previous{};
            for (const auto& input : owner->controller_inputs) {
                // A load barrier's boundary is stamped with the barrier tick itself, which has not run yet.
                const auto loaded = std::find_if(impl_->load_fixups.begin(), impl_->load_fixups.end(), [&](const auto& command) {
                    return command.key == input.outer && seat_change(command);
                });
                if (!(previous < input.outer) || input.outer.tick > impl_->tick
                    || (input.outer.tick == impl_->tick && loaded == impl_->load_fixups.end())
                    || input.body.size() > tactical::replay_max_bytes)
                    return fail<void>("invalid saved controller boundary order");
                previous = input.outer;
                auto decoded = tactical::decode_command_body(input.body, owner->conflict.tactical);
                if (!decoded) return core::Result<void>::failure(decoded.error());
                const bool transition = std::holds_alternative<tactical::BattleControlPayload>(decoded.value().payload);
                const auto outer = std::find_if(impl_->executed.begin(), impl_->executed.end(), [&](const auto& command) {
                    return command.key == input.outer;
                });
                if (transition && loaded != impl_->load_fixups.end()) {
                    if (std::get<tactical::BattleControlPayload>(decoded.value().payload).departed != input.outer.seat
                        || input.producer_sequence != 0) return fail<void>("saved controller boundary provenance mismatch");
                    continue;
                }
                if (outer == impl_->executed.end()
                    || (transition && !std::holds_alternative<galactic::SeatLeave>(outer->payload)
                        && !std::holds_alternative<galactic::SeatRejoin>(outer->payload))
                    || (!transition && !std::holds_alternative<galactic::TacticalLayerCommand>(outer->payload)))
                    return fail<void>("saved controller boundary has no recorded outer command");
                if ((!transition && decoded.value().issuing_seat != input.outer.seat)
                    || (transition && (std::get<tactical::BattleControlPayload>(decoded.value().payload).departed != input.outer.seat
                        || input.producer_sequence != 0))) return fail<void>("saved controller boundary provenance mismatch");
            }
            return core::Result<void>::success();
        };
        if (auto restored = restore_child(child, impl_->child); !restored) return restored;
        if (auto restored = restore_child(staged, impl_->staged); !restored) return restored;
        impl_->refresh_system_hold();
        if (resolver) {
            if (!impl_->auto_state_reader || !auto_resolve_needs_service()) throw Invalid("missing saved auto-resolve owner");
            if (auto restored = impl_->auto_state_reader(*resolver, impl_->admission->conflict, *impl_->world().snapshot()); !restored) return restored;
        }
        auto canonical = save_checkpoint_state(pool);
        if (!canonical || !std::equal(bytes.begin(), bytes.end(), canonical.value().begin(), canonical.value().end()))
            throw Invalid("noncanonical direct game barrier");
        return core::Result<void>::success();
    } catch (const Invalid& error) { return fail<void>(error.what()); }
}

core::Result<GameRecording> GameSession::checkpoint_recording() const {
    if (impl_->failure) return core::Result<GameRecording>::failure(*impl_->failure);
    if (impl_->campaign_switch) // WST-95: this session is about to be replaced by the campaign a plot named
        return fail<GameRecording>("a switch to campaign " + impl_->campaign_switch->campaign
            + " is pending: the session is about to end and cannot be saved");
    for (const auto& [key, command] : impl_->pending)
        if (const auto* order = std::get_if<galactic::TacticalLayerCommand>(&command.payload); order && order->paused)
            return fail<GameRecording>("a paused-frame call-in waits for its tick: the session cannot be saved");
    auto result = recording();
    const auto pending_begin = result.commands.commands.size();
    for (const auto& [key, command] : impl_->pending) {
        result.commands.commands.push_back(command);
        result.commands.final_tick_count = std::max(result.commands.final_tick_count, key.tick + 1);
    }
    // Held input can predate already executed controls. Both ranges are ordered; merge them without restamping.
    std::inplace_merge(result.commands.commands.begin(),
        result.commands.commands.begin() + static_cast<std::ptrdiff_t>(pending_begin), result.commands.commands.end(),
        [](const auto& a, const auto& b) { return a.key < b.key; });
    for (const auto& [tick, conflict] : impl_->replay_conflicts) result.conflicts.push_back({tick, conflict});
    for (const auto& [id, selected] : impl_->replay_selected) { (void)id; result.conflicts.push_back(selected); }
    std::sort(result.conflicts.begin(), result.conflicts.end(), [](const auto& a, const auto& b) {
        return std::tie(a.entry_tick, a.conflict.id) < std::tie(b.entry_tick, b.conflict.id);
    });
    if (impl_->staged) result.conflicts.push_back({impl_->tick, impl_->staged->conflict});
    for (const auto& [tick, admission] : impl_->replay_admissions) { (void)tick; result.admissions.push_back(admission); }
    for (const auto& entry : impl_->queued_admissions) result.admissions.push_back(entry);
    for (const auto& entry : result.admissions) result.commands.final_tick_count = std::max(result.commands.final_tick_count, entry.entry_tick + 1);
    for (const auto& entry : result.conflicts) result.commands.final_tick_count = std::max(result.commands.final_tick_count, entry.entry_tick + 1);
    for (const auto& entry : result.commands.setup.outcomes) result.commands.final_tick_count = std::max(result.commands.final_tick_count, entry.completed_tick);
    for (const auto& [tick, command] : impl_->replay_fixups) result.load_fixups.push_back(command);
    return core::Result<GameRecording>::success(std::move(result));
}
std::span<const std::uint8_t> GameSession::network_resume_state() const noexcept { return impl_->network_resume_state; }
core::Result<void> GameSession::retain_network_resume_state(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > 64U * 1024U) return fail<void>("network resume state exceeds its roster budget");
    impl_->network_resume_state.assign(bytes.begin(), bytes.end());
    return core::Result<void>::success();
}
core::Result<void> GameSession::retain_network_producer_sequences(const std::map<sim::SeatId, std::uint64_t>& cursors) {
    if (cursors.size() > galactic::galactic_max_seats) return fail<void>("network producer cursor count exceeds seats");
    for (const auto& [seat, sequence] : cursors) {
        const auto* issuer = impl_->seat(seat);
        if (!issuer || issuer->kind != sim::SeatKind::human) return fail<void>("network producer cursor has no human seat");
        (void)sequence;
    }
    for (const auto& [seat, sequence] : cursors) {
        auto [at, inserted] = impl_->network_producer_sequences.emplace(seat, sequence);
        if (!inserted) at->second = std::max(at->second, sequence);
    }
    return core::Result<void>::success();
}
std::map<sim::SeatId, std::uint64_t> GameSession::producer_sequences() const {
    auto result = impl_->network_producer_sequences;
    for (const auto& [seat, cursor] : impl_->last) {
        auto [at, inserted] = result.emplace(seat, cursor.second);
        if (!inserted) at->second = std::max(at->second, cursor.second);
    }
    return result;
}
const HistoryBase& GameSession::history_base() const noexcept { return impl_->history; }
core::Result<HistoryBoundary> history_frontier_of(const GameRecording& recording,
    std::span<const std::uint8_t> replay_bytes, const std::uint64_t completed_tick) {
    HistoryBoundary out; out.tick = completed_tick; out.last_key = recording.base.at.last_key;
    std::vector<std::uint8_t> chained(recording.base.at.digest.begin(), recording.base.at.digest.end());
    chained.insert(chained.end(), replay_bytes.begin(), replay_bytes.end());
    out.digest = core::sha256(chained);
    if (!recording.commands.commands.empty()) {
        const auto key = recording.commands.commands.back().key;
        if (!out.last_key || *out.last_key < key) out.last_key = key;
    }
    return core::Result<HistoryBoundary>::success(std::move(out));
}
core::Result<HistoryBoundary> GameSession::history_frontier() const {
    core::work::bump(core::work::Kind::history_frontier);
    auto recorded = checkpoint_recording();
    if (!recorded) return core::Result<HistoryBoundary>::failure(recorded.error());
    auto replay = galactic::write_replay(recorded.value().commands);
    if (!replay) return core::Result<HistoryBoundary>::failure(replay.error());
    return history_frontier_of(recorded.value(), replay.value(), impl_->tick);
}
void GameSession::schedule_history_rebase(HistoryBoundary boundary) { impl_->scheduled_base = std::move(boundary); }
bool GameSession::history_rebase_scheduled() const noexcept { return impl_->scheduled_base.has_value(); }
void GameSession::cancel_history_rebase() noexcept { impl_->scheduled_base.reset(); }
core::Result<void> GameSession::append_recording_window(const GameRecording& window) {
    auto& impl = *impl_;
    if (impl.failure) return core::Result<void>::failure(*impl.failure);
    impl.rebase_history();
    if (window.base != impl.history || impl.history.at.tick != impl.tick || impl.child || impl.staged)
        return fail<void>("recorded window does not start at this session's history boundary", galactic::diagnostic_codes::replay_malformed);
    if (window.multiplayer_vote_timeout != impl.multiplayer_vote_timeout)
        return fail<void>("recorded window changes the battle vote timeout", galactic::diagnostic_codes::replay_malformed);
    const auto from = impl.tick;
    if (auto valid = galactic::validate_replay(window.commands); !valid) return valid;
    if (window.commands.final_tick_count < from) return fail<void>("recorded window ends before its boundary");
    if (auto followed = commands_follow_admissions(window.commands.commands, window.load_fixups,
            [&](const sim::SeatId id) { return impl.seat(id) != nullptr; }); !followed)
        return followed;
    std::set<sim::EntityId> ids;
    for (const auto& entry : window.conflicts) ids.insert(entry.conflict.id);
    for (const auto& entry : window.admissions) ids.insert(entry.conflict.id);
    for (const auto& command : window.commands.commands) {
        if (command.key.tick < from) return fail<void>("recorded window starts before its boundary");
        if (impl.pending.contains(command.key)) continue;
        if (const auto* tactical_input = std::get_if<galactic::TacticalLayerCommand>(&command.payload);
            tactical_input && !ids.contains(tactical_input->conflict))
            return fail<void>("recorded tactical command names an absent conflict entry");
        impl.pending.emplace(command.key, command);
        impl.last.insert_or_assign(command.key.seat, std::pair{command.key.tick, command.key.sequence});
    }
    std::set<sim::EntityId> known;
    for (const auto& [tick, conflict] : impl.replay_conflicts) known.insert(conflict.id);
    for (const auto& [id, selected] : impl.replay_selected) known.insert(id);
    for (const auto& [tick, admission] : impl.replay_admissions) known.insert(admission.conflict.id);
    for (const auto& entry : impl.queued_admissions) known.insert(entry.conflict.id);
    for (const auto& entry : window.conflicts) {
        if (entry.entry_tick < from || known.contains(entry.conflict.id)) continue;
        if (entry.entry_tick >= window.commands.final_tick_count || !entry.conflict.id)
            return fail<void>("recorded conflict is outside its window");
        // One conflict enters per tick (from_recording's rule): a second one is a malformed window, never dropped in silence.
        if (!impl.replay_conflicts.emplace(entry.entry_tick, entry.conflict).second)
            return fail<void>("recorded window enters two conflicts on one tick", galactic::diagnostic_codes::replay_malformed);
    }
    // Every admitted conflict, including one admitted before the boundary, is later selected by its recorded choice.
    std::set<sim::EntityId> admitted;
    for (const auto& entry : window.admissions) {
        if (!entry.conflict.id || !admitted.insert(entry.conflict.id).second
            || static_cast<std::uint8_t>(entry.arbitration.route) > static_cast<std::uint8_t>(ConflictRoute::tactical)
            || static_cast<std::uint8_t>(entry.arbitration.overrun) > static_cast<std::uint8_t>(OverrunLoser::invader))
            return fail<void>("invalid recorded conflict admission");
        if (entry.entry_tick < from || known.contains(entry.conflict.id)) continue;
        if (entry.entry_tick >= window.commands.final_tick_count) return fail<void>("recorded conflict admission is outside its window");
        impl.replay_admissions.emplace(entry.entry_tick, entry);
    }
    std::erase_if(impl.replay_conflicts, [&](const auto& row) {
        if (!admitted.contains(row.second.id)) return false;
        impl.replay_selected.emplace(row.second.id, RecordedConflict{row.first, row.second}); return true;
    });
    impl.conflict_services = impl.conflict_services || window.conflict_services || !window.admissions.empty();
    impl.world().enable_conflict_requests(impl.conflict_services);
    for (const auto& fixup : window.load_fixups) {
        if (fixup.key.tick < from) continue;
        const auto staged = impl.replay_fixups.equal_range(fixup.key.tick);
        const bool held = std::any_of(staged.first, staged.second, [&](const auto& row) { return row.second == fixup; })
            || std::find(impl.load_fixups.begin(), impl.load_fixups.end(), fixup) != impl.load_fixups.end();
        if (held) continue;
        const bool admission = std::holds_alternative<galactic::SeatAdmit>(fixup.payload);
        if ((!admission && !std::holds_alternative<galactic::PostLoadFixup>(fixup.payload) && !std::holds_alternative<galactic::SeatRejoin>(fixup.payload)
            && !std::holds_alternative<galactic::SeatLeave>(fixup.payload))
            || fixup.key.tick > window.commands.final_tick_count
            || (impl.seat(fixup.key.seat) == nullptr) != admission
            || (!impl.replay_fixups.empty() && fixup.key.tick < impl.replay_fixups.rbegin()->first))
            return fail<void>("invalid load prologue");
        impl.replay_fixups.emplace(fixup.key.tick, fixup);
    }
    return impl.world().stage_native_replay(window.commands.native_effects, window.commands.final_tick_count, impl.history.native_dropped,
        window.commands.native_authors);
}
void GameSession::Impl::rebase_history() {
    if (!scheduled_base) return;
    // A paused multiplayer child can still own input stamped before this checkpoint. Keep the previous
    // history window in that case: cutting at the save would put the eventual execution before its base.
    // A later save/load without held input can compact normally; no command is restamped or discarded.
    if (world().multiplayer() && ((!pending.empty() && pending.begin()->first.tick < scheduled_base->tick)
        || (child && !child->controller_inputs.empty()))) {
        scheduled_base.reset();
        return;
    }
    const auto boundary = *scheduled_base; scheduled_base.reset();
    // An unfinished conflict keeps the count of its tactical envelopes (the child cursor bound reads it on restore).
    for (const auto& command : executed)
        if (const auto* order = std::get_if<galactic::TacticalLayerCommand>(&command.payload); order && !ended.contains(order->conflict))
            ++history.child_attempts[order->conflict];
        else if (child && child->conflict.tactical.controllers && (std::holds_alternative<galactic::SeatLeave>(command.payload)
            || std::holds_alternative<galactic::SeatRejoin>(command.payload)))
            ++history.child_attempts[child->conflict.id];
    std::erase_if(history.child_attempts, [&](const auto& row) { return ended.contains(row.first); });
    history.executed_dropped += executed.size(); executed.clear();
    world().rebase_history(); history.native_dropped = world().native_dropped();
    history.at = boundary;
    std::erase_if(load_fixups, [&](const auto& command) {
        if (command.key.tick >= boundary.tick) return false;
        if (child && child->conflict.tactical.controllers && (std::holds_alternative<galactic::SeatLeave>(command.payload)
            || std::holds_alternative<galactic::SeatRejoin>(command.payload))) ++history.child_attempts[child->conflict.id];
        return true;
    });
    // A finished conflict's selection is history; the auto-resolve return still reads its admission until applied.
    const auto finished = [&](const auto& entry) {
        const auto id = entry.conflict.id;
        return entry.entry_tick < boundary.tick && ended.contains(id)
            && std::none_of(world().pending_outcomes().begin(), world().pending_outcomes().end(),
                [&](const auto& outcome) { return outcome.conflict == id; });
    };
    std::erase_if(conflicts, finished); std::erase_if(admissions, finished);
}
core::Result<void> GameSession::apply_load_fixup(const galactic::GameCommand& command) {
    if (command.key.tick != impl_->tick
        || (!std::holds_alternative<galactic::PostLoadFixup>(command.payload) && !std::holds_alternative<galactic::SeatAdmit>(command.payload)
            && !std::holds_alternative<galactic::SeatRejoin>(command.payload) && !std::holds_alternative<galactic::SeatLeave>(command.payload)))
        return fail<void>("load prologue needs the current session frontier");
    const std::array controls{command};
    // WGUI-102 / TR-01: active-mode frames and synchronized logical FPS, never
    // the retained parent's timer or either mode's wall-clock speed setting.
    const auto observer_clock = impl_->child
        ? std::optional(std::pair{impl_->child->session.world().completed_tick(), tactical::logical_frames_per_second})
        : std::nullopt;
    // #10670: a seat leaving or taken back at a load barrier changes a running battle as it does live.
    const bool seat_change = impl_->child && (std::holds_alternative<galactic::SeatLeave>(command.payload)
        || std::holds_alternative<galactic::SeatRejoin>(command.payload));
    const auto leaving_player = seat_change ? impl_->player(command.key.seat) : tactical::PlayerId{};
    const bool departure = seat_change && impl_->departs_battle(command, leaving_player);
    auto applied = impl_->world().apply_session_controls(controls, false, false, observer_clock);
    if (!applied) return applied;
    // WGS player-load normalization may clear depth, but an open summary still owns its hold.
    if (impl_->summary_conflict && !impl_->world().clock().pause_depth) {
        if (auto held = impl_->world().adjust_conflict_pause(true); !held) return held;
    }
    if (seat_change)
        if (auto changed = impl_->change_battle_control(command, leaving_player, departure, impl_->load_diagnostics); !changed)
            return changed;
    // WST-42: a running battle keeps the fog it was saved with; its plot no longer hands an earlier switch-off to the campaign.
    if (const auto* load = std::get_if<galactic::PostLoadFixup>(&command.payload); load && load->fog_on) {
        if (impl_->story_engine) impl_->story_engine->turn_fog_on();
        if (impl_->child && impl_->child_story) {
            impl_->child_story->turn_fog_on();
            // The plot's state is part of the battle's script digest, which the next save writes before the battle steps again.
            auto scripts = impl_->child->session.script_state_hash();
            if (!scripts) return core::Result<void>::failure(scripts.error());
            impl_->child->script_hash = std::move(scripts).value();
        }
    }
    if (impl_->child) impl_->child->galaxy_hash = impl_->galaxy_hash().value();
    impl_->load_fixups.push_back(command);
    return core::Result<void>::success();
}
core::Result<void> GameSession::admit_human_seats(const std::span<const galactic::PlayerId> extra_players, const std::span<const sim::SeatId> seats) {
    if (!seats.empty() && seats.size() != extra_players.size()) return fail<void>("each admitted seat needs its faction");
    if (extra_players.empty()) return core::Result<void>::success();
    if (impl_->failure) return core::Result<void>::failure(*impl_->failure);
    if (!impl_->world().multiplayer()) return fail<void>("seats can be admitted only into a multiplayer game");
    // The seat table is read once: each command names its own new seat, so the whole plan is fixed before any applies.
    auto plan = galactic::plan_seat_admissions(impl_->world().seats(), extra_players, impl_->tick);
    for (std::size_t at = 0; at < seats.size(); ++at) plan[at].key.seat = seats[at];
    for (const auto& command : plan)
        if (auto applied = apply_load_fixup(command); !applied) return applied;
    return core::Result<void>::success();
}
core::Result<galactic::GameCommand> GameSession::plan_seat_admission(const galactic::PlayerId player, const sim::SeatId seat) const {
    const std::array players{player};
    auto command = galactic::plan_seat_admissions(impl_->world().seats(), players, impl_->tick).front();
    if (seat.value != 0) command.key.seat = seat;
    if (auto valid = validate_seat_admission(command); !valid) return core::Result<galactic::GameCommand>::failure(valid.error());
    return core::Result<galactic::GameCommand>::success(std::move(command));
}
bool GameSession::battle_unsettled() const noexcept {
    const auto& impl = *impl_;
    return impl.child || impl.staged || impl.admission || !impl.queued_admissions.empty() || !impl.waiting_admissions.empty()
        || (!impl.world().pending_outcomes().empty() && impl.world().pending_outcomes().front().completed_tick <= impl.tick + 1);
}
core::Result<void> GameSession::validate_seat_admission(const galactic::GameCommand& command) const {
    const auto& impl = *impl_;
    if (impl.failure) return core::Result<void>::failure(*impl.failure);
    const auto* admit = std::get_if<galactic::SeatAdmit>(&command.payload);
    if (!admit) return fail<void>("not a seat admission");
    if (!impl.world().multiplayer()) return fail<void>("seats can be admitted only into a multiplayer game");
    if (command.key.tick != impl.tick || impl.tick >= galactic::galactic_max_ticks)
        return fail<void>("a seat admission needs the current session frontier");
    // Owner, 12-24 (first version): nobody joins while a battle is chosen, fought or returned.
    if (battle_unsettled()) return fail<void>("seat admission refused: a battle is in progress");
    if (impl.replay_fixups.contains(impl.tick)) return fail<void>("a load prologue already waits for this tick");
    if (const auto problem = impl.world().seat_admission_refusal(command.key.seat, *admit))
        return fail<void>("seat admission refused: " + *problem);
    // The lobby slot and the side follow from the agreed seat table alone. So does the seat id: the next one, or a later row of the
    // match's table when the persons of the rows before it never came in. A replay takes no id further above the setup's seats.
    const std::array players{admit->player};
    auto planned = galactic::plan_seat_admissions(impl.world().seats(), players, impl.tick).front();
    const auto& first_seats = impl.world().setup().seats;
    if (planned.key.seat < command.key.seat && !first_seats.empty()
        && command.key.seat.value <= first_seats.back().seat_id.value + galactic::galactic_max_human_seats) planned.key.seat = command.key.seat;
    if (planned != command)
        return fail<void>("seat admission refused: it is not the one the agreed seat table gives");
    return core::Result<void>::success();
}
core::Result<void> GameSession::stage_seat_admission(const galactic::GameCommand& command) {
    if (auto valid = validate_seat_admission(command); !valid) return valid;
    impl_->replay_fixups.emplace(command.key.tick, command);
    return core::Result<void>::success();
}
core::Result<void> GameSession::reseat_human_seats(const std::span<const sim::SeatId> seats) {
    if (seats.empty()) return core::Result<void>::success();
    if (impl_->failure) return core::Result<void>::failure(*impl_->failure);
    for (const auto id : seats) {
        const auto* seat = impl_->seat(id);
        if (seat == nullptr || seat->kind != sim::SeatKind::human || seat->active) return fail<void>("seat_not_departed");
        if (auto applied = apply_load_fixup({{impl_->tick, id, 0}, galactic::SeatRejoin{}}); !applied) return applied;
    }
    return core::Result<void>::success();
}
core::Result<void> GameSession::depart_human_seats(const std::span<const sim::SeatId> seats) {
    if (seats.empty()) return core::Result<void>::success();
    if (impl_->failure) return core::Result<void>::failure(*impl_->failure);
    for (const auto id : seats) {
        const auto* seat = impl_->seat(id);
        if (seat == nullptr || seat->kind != sim::SeatKind::human || !seat->active) return fail<void>("seat_not_active");
        if (auto applied = apply_load_fixup({{impl_->tick, id, 0}, galactic::SeatLeave{}}); !applied) return applied;
    }
    return core::Result<void>::success();
}
core::Result<void> GameSession::apply_restore_prologue() {
    while (!impl_->replay_fixups.empty() && impl_->replay_fixups.begin()->first == impl_->tick) {
        const auto command = impl_->replay_fixups.begin()->second;
        auto applied = apply_load_fixup(command);
        if (!applied) return applied;
        impl_->replay_fixups.erase(impl_->replay_fixups.begin());
    }
    return core::Result<void>::success();
}
core::Result<std::optional<BattleCheckpoint>> GameSession::save_battle_checkpoint() const {
    using Save = std::optional<BattleCheckpoint>;
    if (impl_->failure) return core::Result<Save>::failure(*impl_->failure);
    if (!impl_->child) return core::Result<Save>::success({});
    auto state = impl_->child->session.world().save_checkpoint_state();
    if (!state) return core::Result<Save>::failure(state.error());
    auto scripts = impl_->child->session.save_scripts();
    if (!scripts) return core::Result<Save>::failure(scripts.error());
    return core::Result<Save>::success(BattleCheckpoint{std::move(state).value(), std::move(scripts).value(),
        impl_->child->sequences, impl_->child->killers, impl_->timelines->child->value,
        impl_->timelines->child->completed_tick, impl_->child->conflict.tactical.controllers
            ? std::optional(impl_->child->controller_inputs) : std::nullopt, impl_->child->story_reinforcements});
}
core::Result<void> GameSession::restore_battle_checkpoint(const BattleCheckpoint& saved,
    const tactical::TacticalReplay& log, const std::uint64_t completed,
    const sim::PartitionExecutor& executor) {
    if (saved.timeline < 0) return fail<void>("WGA-378: invalid saved child timeline");
    if (!impl_->child || impl_->child->session.completed_tick() != 0 || completed < impl_->tick
        || completed > galactic::galactic_max_ticks
        || completed - impl_->tick < saved.scripts.completed_tick || log.setup != impl_->child->conflict.tactical)
        return fail<void>("child checkpoint does not match its entry and shared barrier");
    // The timeline's serviced tick lags the parent across save-only and paused barriers: restore it, never derive it.
    if (!impl_->timelines->child || saved.timeline_tick < impl_->timelines->child->completed_tick || saved.timeline_tick > completed)
        return fail<void>("WGA-378: invalid saved child timeline tick");
    // Restore before child scheduler/native configuration can evaluate a token.
    impl_->timelines->child = ModeTimelineSnapshot{{SessionMode::battle, impl_->child->conflict.id}, saved.timeline_tick, saved.timeline};
    impl_->timelines->child_slot = std::make_shared<Impl::ChildTimelinePublication>(Impl::ChildTimelinePublication{*impl_->timelines->child, false});
    auto content = impl_->services(impl_->child->conflict).content(impl_->child->conflict);
    if (!content) return core::Result<void>::failure(content.error());
    auto world = tactical::TacticalSession::from_replay(log, content.value());
    if (!world) return core::Result<void>::failure(world.error());
    if (auto loaded = world.value().load_checkpoint_state(saved.state); !loaded) return loaded;
    if (world.value().completed_tick() != saved.scripts.completed_tick)
        return fail<void>("child state and host clocks differ");
    auto scripts = impl_->scripts_for(impl_->child->conflict);
    if (!scripts) return core::Result<void>::failure(scripts.error());
    auto hosted = authoritative::ScriptedTacticalSession::restore(std::move(world).value(), std::move(scripts).value(), saved.scripts);
    if (!hosted) return core::Result<void>::failure(hosted.error());
    if (impl_->services(impl_->child->conflict).configure) {
        if (auto configured = impl_->services(impl_->child->conflict).configure(hosted.value()); !configured) return configured;
    }
    hosted.value().set_state_hasher(impl_->hasher);
    hosted.value().set_authoritative_hash(true);
    auto script_hash = hosted.value().script_state_hash();
    if (!script_hash) return core::Result<void>::failure(script_hash.error());
    // WGS-44/62/65/66: keep the parent and its controls, restore the child's barrier,
    // and retain attribution/cursors for the eventual ordinary return route.
    impl_->restoring_child = true;
    while (impl_->tick < completed) {
        auto stepped = step(executor);
        if (!stepped) { impl_->restoring_child = false; return core::Result<void>::failure(stepped.error()); }
    }
    impl_->restoring_child = false;
    // #10201: the saved battle already holds the paused-frame call-ins of the tick it was saved at; they are not run again.
    for (auto at = impl_->pending.lower_bound(galactic::CommandOrderKey{impl_->tick, {}, 0});
        at != impl_->pending.end() && at->first.tick == impl_->tick;) {
        const auto* order = std::get_if<galactic::TacticalLayerCommand>(&at->second.payload);
        if (!order || !order->paused) { ++at; continue; }
        impl_->executed.push_back(std::move(at->second));
        at = impl_->pending.erase(at);
    }
    if (saved.controller_inputs.has_value() != impl_->child->conflict.tactical.controllers.has_value())
        return fail<void>("saved controller continuation presence differs from child policy");
    if (saved.controller_inputs) impl_->child->controller_inputs = *saved.controller_inputs;
    if (!reinforcement_rows_match(log.commands, saved.story_reinforcements))
        return fail<void>("saved story reinforcements differ from the battle's recording");
    // The battle's steps did not run here, so the galaxy has not made the saved rows' objects: make them again in order.
    // The removals elsewhere replay from the native journal; the return schedule is restored from its own section.
    const auto creations = reinforcement_creations(log.commands);
    for (std::size_t i = 0; i < saved.story_reinforcements.size(); ++i) {
        const auto& row = saved.story_reinforcements[i];
        if (!row.object) continue;
        if (!impl_->story_spawner) return fail<void>("a saved story reinforcement needs the story spawner to be restored");
        auto made = impl_->story_spawner(impl_->world(), creations[i]->owner, impl_->child->conflict.planet, creations[i]->type, executor);
        if (!made) return core::Result<void>::failure(made.error());
        if (made.value().object != row.object) return fail<void>("a restored story reinforcement differs from its saved object"
            + (made.value().refusal.empty() ? std::string{} : ": " + made.value().refusal));
    }
    impl_->child->story_reinforcements = saved.story_reinforcements;
    if (impl_->child->sequences != saved.sequences) return fail<void>("child command cursors differ from recording");
    for (const auto& [id, killer] : saved.killers) {
        if (id == 0 || (killer != 0 && !tactical::is_leave_marker(killer) && std::none_of(log.setup.players.begin(), log.setup.players.end(),
            [&](const auto& row) { return row.player_id == killer; }))) return fail<void>("invalid child death attribution");
    }
    hosted.value().set_shared_mode_service([owner = impl_.get()] { return owner->update_child_timeline(); });
    impl_->child->session = std::move(hosted).value();
    impl_->timelines->child = ModeTimelineSnapshot{{SessionMode::battle, impl_->child->conflict.id}, saved.timeline_tick, saved.timeline};
    impl_->timelines->child_slot->snapshot = *impl_->timelines->child;
    impl_->child->killers = saved.killers;
    impl_->child->script_hash = std::move(script_hash).value();
    impl_->child->world_hash = sim::StateHash(impl_->child->session.world().state_sha256());
    return core::Result<void>::success();
}
} // namespace eawr::campaign
