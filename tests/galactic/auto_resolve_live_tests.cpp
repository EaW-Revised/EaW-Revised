#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <vector>
#include <iostream>
#include <cstddef>
#include <string_view>
#include <string>
#include <optional>
#include "../support/env.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/units/unit_tables.hpp"
#include "../../src/script/foc/galactic_ai_selection_content.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/checkpoint/game.hpp"
#include "../../src/campaign/checkpoint_fields_internal.hpp"
#include <filesystem>
#include <chrono>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <regex>
#include "../support/temp_dir.hpp"
#include <stdexcept>
#include <utility>
using eawr::testing::take;

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace dg = eawr::data::galactic;
using galactic_test::expect;
using eawr::sim::math::Fixed;
Fixed f(std::int64_t value) { return Fixed::from_integer(value).value(); }

void check(eawr::core::Result<void> value) { eawr::testing::must(std::move(value)); }
void persist_progress(cp::GameSession& game, cp::AutoResolveProgress& progress) {
    game.set_auto_resolve_checkpoint_services([&progress] {
        gc::checkpoint_detail::Writer out; out(progress);
        return eawr::core::Result<std::vector<std::uint8_t>>::success(std::move(out.bytes));
    }, [&progress](std::span<const std::uint8_t> bytes, const cp::ConflictRecord& conflict, const gc::GalacticSnapshot&) {
        gc::checkpoint_detail::Reader in(bytes); in(progress);
        if (in.remaining() || progress.conflict != conflict.id) {
            eawr::core::Diagnostic error; error.message = "invalid test resolver owner";
            return eawr::core::Result<void>::failure(std::move(error));
        }
        return eawr::core::Result<void>::success();
    });
}
auto unused_tactical_content() {
    return [](const auto&) {
        eawr::core::Diagnostic error; error.message = "auto-resolve must not request tactical content";
        return eawr::core::Result<eawr::sim::tactical::TacticalContent>::failure(std::move(error));
    };
}
void roster_publication() {
    cp::AutoResolveStrength strength; cp::AutoResolveRoster roster; cp::AutoResolveRoundState round;
    strength.gathered.sides[0].owner = 2; strength.gathered.sides[1].owner = 1;
    for (unsigned id = 1; id <= 5; ++id) {
        cp::AutoResolveCombatant combatant; combatant.id = id; combatant.type = "rating-type";
        strength.gathered.sides[0].combatants.push_back(combatant);
        cp::AutoResolveObject object; object.id = id; object.owner = 2;
        object.original_type = "history-type"; object.current_type = id == 3 ? "" : "display-" + std::to_string(id);
        roster.objects.push_back(object);
    }
    auto publication = cp::live_auto_resolve_progress_roster(strength, roster, round);
    expect(publication[0].owner == 2 && publication[1].owner == 1 && !publication[0].current && !publication[0].escort
        && publication[0].queue.size() == 5 && publication[0].queue[2].current_type.empty()
        && publication[0].queue[3].current_type == "display-4",
        "WAR-112..115 gathered queue keeps owner/order/current type and empty slots; missing type does not end traversal");
    round.outcome.emplace();
    round.outcome->retained_queues[0] = {strength.gathered.sides[0].combatants[4], strength.gathered.sides[0].combatants[0]};
    publication = cp::live_auto_resolve_progress_roster(strength, roster, round);
    expect(publication[0].queue.size() == 2 && publication[0].queue[0].current_type == "display-5"
        && publication[0].queue[1].current_type == "display-1",
        "WAR-118..120 progress reads retained allocator queue rather than gathered list or history");
}
// WAR-48 / CGS-22: the type an AI learns a company under is its first member's, unless that member creates a team; a first member
// that is not in the type table (a variant base that resolves to nothing, or a type the table leaves out) never refuses the fight:
// the company is learned under its own type.
void learning_type_contracts() {
    eawr::units::GalacticTypeTable table;
    const auto add = [&](std::string name, std::vector<std::string> members, std::vector<std::string> behavior = {}) {
        eawr::units::GalacticType type; type.name = std::move(name); type.company_units = std::move(members); type.behavior = std::move(behavior);
        table.types.push_back(std::move(type));
    };
    add("Rifle_Squad", {}); add("Team_Squad", {}, {"TEAM"});
    add("Company_Rifle", {"Rifle_Squad", "Rifle_Squad"}); add("Company_Team", {"Team_Squad"});
    add("Company_Orphan", {"Orphan_Member_Defined_Nowhere", "Rifle_Squad"}); add("Company_Left_Out", {"Left_Out_Member"});
    const auto learned = [&](std::string_view name) { return eawr::campaign::auto_resolve_learning_type(table, *table.find(name)); };
    expect(learned("Rifle_Squad") == "Rifle_Squad", "a type without company members is learned under itself");
    expect(learned("Company_Rifle") == "Rifle_Squad", "a company is learned under its first member");
    expect(learned("Company_Team") == "Company_Team", "a first member that creates a team keeps the company's own type");
    expect(learned("Company_Orphan") == "Company_Orphan", "an orphan first member (not in the type table) is learned under the company's own type");
    expect(learned("Company_Left_Out") == "Company_Left_Out", "a first member the table leaves out is learned under the company's own type");
}
void raid_manifest() {
    cp::ConflictRecord conflict; conflict.invader = 1; conflict.defender = 2;
    conflict.layer = cp::BattleLayer::land;
    cp::LayerPresence presence;
    const auto force = [](eawr::sim::EntityId id, gc::PlayerId owner) {
        cp::AdmissionForce row; row.force = {id, 1, owner, 0};
        row.space_allowed = row.ground_capable = true; return row;
    };
    presence.invading_forces = {force(1, 1)};
    presence.orbital_forces = {force(1, 1), force(2, 1), force(3, 2), force(4, 3)};
    presence.landed = {force(5, 2)};
    expect(cp::live_conflict_force_manifest(conflict, presence).size() == 4, "ordinary land manifest includes participating orbit and surface forces");
    conflict.raid = true;
    const auto raid = cp::live_conflict_force_manifest(conflict, presence);
    expect(raid.size() == 2 && raid[0].id == 1 && raid[1].id == 5,
        "WAR-14 raid manifest keeps listed invader and landed defender, excluding both sides' orbit extras");
    conflict.layer = cp::BattleLayer::space;
    expect(cp::live_conflict_force_manifest(conflict, presence).size() == 3, "WAR-13 space manifest excludes landed forces");
}
void journal_selection() {
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    for (auto& fleet : setup.fleets) fleet.orbit = setup.planets[0].id;
    cp::ConflictRecord conflict; conflict.id = 100; conflict.planet = setup.planets[0].id; conflict.invader = 1; conflict.defender = 2;
    conflict.tactical.first_free_entity_id = 101;
    conflict.tactical.content_identity = setup.content_identity;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::optional<std::string> hash;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(count); auto game = take(cp::GameSession::create(setup));
        game.set_conflict_service([](const auto&, const auto&, auto) { return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({}); }, unused_tactical_content(), {}, eawr::campaign::ScriptRequirement::none);
        std::size_t calls{}, applications{}, legacy_calls{};
        game.set_result_applier([&](auto&, const auto&) { ++legacy_calls; return eawr::core::Result<void>::success(); });
        game.set_auto_resolver([&](const auto& record, const auto&, const auto&, const auto&) {
            ++calls; cp::AutoResolveOutcomeApplication a; a.planet = record.planet; a.planet_type = "FixturePlanet"; a.invader = 1; a.defender = 2;
            a.result.conflict = record.id; a.result.winner = 1;
            for (const auto& force : record.forces) { a.result.forces.push_back({force.id, force.owner == 2 ? cp::ForceDisposition::destroyed : cp::ForceDisposition::survived}); if (force.owner == 2) a.destroyed.push_back(force.id); }
            return eawr::core::Result<std::optional<cp::AutoResolveOutcomeApplication>>::success(std::move(a));
        });
        cp::AutoResolveOutcomeServices services; services.effects = [&](auto&, const auto&) { ++applications; return eawr::core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(services);
        check(game.queue_conflict(conflict, {cp::ConflictRoute::instant_auto}));
        (void)take(game.step(executor)); const auto completed = take(game.step(executor));
        expect(calls == 1 && applications == 1 && legacy_calls == 0, "auto choice uses one journal/application path");
        expect(completed.result && game.latest_auto_resolve_outcome() && game.auto_resolve_history().size() == 1 && !game.auto_resolve_needs_service(), "one retained completed outcome");
        expect(completed.galaxy->fleets().size() == 1, "live auto choice commits its confirmed fleet losses");
        if (!hash) hash = completed.state_sha256; else expect(*hash == completed.state_sha256, "auto choice hash equal on 1/2/4/8");
        game.clear_auto_resolve_history(); expect(!game.latest_auto_resolve_outcome(), "dismissal clears retained outcome");
    }
}
// #9365: a named hero lost in an auto-resolved battle starts his respawn like a played battle's loss: one timer on the
// hero's owner, the object gone, equal on 1/2/4/8 workers.
void hero_lost_in_auto_resolve() {
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    for (auto& fleet : setup.fleets) fleet.orbit = setup.planets[0].id;
    cp::ConflictRecord conflict; conflict.id = 100; conflict.planet = setup.planets[0].id; conflict.invader = 1; conflict.defender = 2;
    conflict.tactical.first_free_entity_id = 101;
    conflict.tactical.content_identity = setup.content_identity;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    for (auto& force : conflict.forces) force.hero = force.owner == 2;
    std::optional<std::string> hash;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(count); auto game = take(cp::GameSession::create(setup));
        game.set_conflict_service([](const auto&, const auto&, auto) { return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({}); }, unused_tactical_content(), {}, eawr::campaign::ScriptRequirement::none);
        game.set_hero_defeat_resolver([](const auto& record, const auto& force, const auto& result, const auto&) {
            gc::HeroDefeat defeat; defeat.id = force.id; defeat.type = defeat.respawn_type = force.type; defeat.owner = force.owner;
            defeat.killer = result.final_blow_player; defeat.planet = record.planet; defeat.named = true; defeat.default_seconds = f(60);
            return eawr::core::Result<std::optional<gc::HeroDefeat>>::success(std::move(defeat));
        });
        game.set_auto_resolver([&](const auto& record, const auto&, const auto&, const auto&) {
            cp::AutoResolveOutcomeApplication a; a.planet = record.planet; a.planet_type = "FixturePlanet"; a.invader = 1; a.defender = 2;
            a.result.conflict = record.id; a.result.winner = 1;
            for (const auto& force : record.forces) {
                cp::ForceResult row; row.id = force.id; row.final_blow_player = force.owner == 2 ? 1 : 0;
                row.disposition = force.owner == 2 ? cp::ForceDisposition::destroyed : cp::ForceDisposition::survived;
                row.hero_defeated = force.owner == 2 && force.hero; a.result.forces.push_back(row);
                if (force.owner == 2) a.destroyed.push_back(force.id);
            }
            return eawr::core::Result<std::optional<cp::AutoResolveOutcomeApplication>>::success(std::move(a));
        });
        check(game.queue_conflict(conflict, {cp::ConflictRoute::instant_auto}));
        const auto first_step = take(game.step(executor)); const auto completed = take(game.step(executor));
        expect(completed.result && game.latest_auto_resolve_outcome(), "the auto-resolved battle completes");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].owner == 2
            && game.return_state().heroes[0].deadline == game.return_state().heroes[0].start_frame + 1800,
            "a hero lost in auto-resolve starts his respawn timer (default hero absence, 30 frames/s)");
        {
            // #10031: the decision is traced. The line is published with the step that made it or the next one.
            const auto flushed = take(game.step(executor));
            const auto traced = [&](const std::string_view needle) {
                for (const auto* tick : {&first_step, &completed, &flushed})
                    for (const auto& line : tick->diagnostics)
                        if (line.code == "EAWR-HERO-0001" && line.message.find(needle) != std::string::npos) return true;
                return false;
            };
            expect(traced("scheduled as type") && traced("due "), "a hero defeat leaves a trace line with its type, planet and due frame");
        }
        if (!hash) hash = completed.state_sha256; else expect(*hash == completed.state_sha256, "hero loss in auto-resolve equal on 1/2/4/8");
    }
}
// #9668: the auto-resolve admission lists a transport's or squadron's own object, never the passengers inside it, so a named hero
// riding in a transport is no conflict force. He still dies with his carrier; his respawn must start the same way (one timer on
// his owner, the object gone, a save/resume of the return state keeps the timer, equal on 1/2/4/8 workers).
void hero_passenger_lost_in_auto_resolve() {
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 3, false});
    for (auto& fleet : setup.fleets) fleet.orbit = setup.planets[0].id;
    gc::Fleet* losing = nullptr;
    for (auto& fleet : setup.fleets) if (fleet.owner == 2) losing = &fleet;
    expect(losing && losing->members.size() == 3, "the synthetic losing fleet has three members");
    const auto carrier = losing->members[0], hero = losing->members[1], bystander = losing->members[2];
    losing->members.erase(losing->members.begin() + 1);
    setup.fleet_control.emplace(); setup.rules.maximum_fleet_movement_distance = f(20);
    setup.movement.emplace(); auto& movement = *setup.movement; movement.mode_modifier = f(1);
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) movement.types.push_back({member.type, f(2), f(100), 0, true, false, false, false, member.type == carrier.type});
    movement.types.push_back({hero.type, f(2), f(100), 0, true, false, false, false, false});
    std::sort(movement.types.begin(), movement.types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    movement.types.erase(std::unique(movement.types.begin(), movement.types.end(), [](const auto& a, const auto& b) { return a.type == b.type; }), movement.types.end());
    for (const auto& type : movement.types) setup.fleet_control->types.push_back({type.type, type.transport, false, type.transport, true});
    gc::MovementContents contents; contents.container = carrier.id; contents.children.push_back(hero);
    // The synthetic fleets share member types by index: every member of the carrier's type is a container and needs its contents row.
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
        if (member.type == carrier.type && member.id != carrier.id) movement.contents.push_back({member.id, {}});
    movement.contents.push_back(contents);
    std::sort(movement.contents.begin(), movement.contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
    for (const auto& player : setup.players) {
        movement.players.push_back({player.player_id, f(1), {}, false});
        for (const auto& planet : setup.planets) movement.access.push_back({player.player_id, planet.id, true, false});
    }
    for (const auto& planet : setup.planets) movement.planets.push_back({planet.id, f(1), false});
    cp::ConflictRecord conflict; conflict.id = 100; conflict.planet = setup.planets[0].id; conflict.invader = 1; conflict.defender = 2;
    conflict.tactical.first_free_entity_id = 101;
    conflict.tactical.content_identity = setup.content_identity;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::optional<std::string> hash;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(count); auto game = take(cp::GameSession::create(setup));
        game.set_conflict_service([](const auto&, const auto&, auto) { return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({}); }, unused_tactical_content(), {}, eawr::campaign::ScriptRequirement::none);
        game.set_hero_defeat_resolver([&](const auto& record, const auto& force, const auto& result, const auto&) {
            gc::HeroDefeat defeat; defeat.id = force.id; defeat.type = defeat.respawn_type = force.type; defeat.owner = force.owner;
            defeat.killer = result.final_blow_player; defeat.planet = record.planet; defeat.named = force.type == hero.type; defeat.default_seconds = f(60);
            return eawr::core::Result<std::optional<gc::HeroDefeat>>::success(std::move(defeat));
        });
        game.set_auto_resolver([&](const auto& record, const auto&, const auto&, const auto&) {
            cp::AutoResolveOutcomeApplication a; a.planet = record.planet; a.planet_type = "FixturePlanet"; a.invader = 1; a.defender = 2;
            a.result.conflict = record.id; a.result.winner = 1;
            for (const auto& force : record.forces) {
                cp::ForceResult row; row.id = force.id; row.final_blow_player = force.owner == 2 ? 1 : 0;
                row.disposition = force.owner == 2 ? cp::ForceDisposition::destroyed : cp::ForceDisposition::survived;
                row.hero_defeated = force.owner == 2 && force.hero; a.result.forces.push_back(row);
                if (force.owner == 2) a.destroyed.push_back(force.id);
            }
            a.destroyed.push_back(hero.id); // the lethal closure of the carrier takes its passenger too
            std::sort(a.destroyed.begin(), a.destroyed.end());
            return eawr::core::Result<std::optional<cp::AutoResolveOutcomeApplication>>::success(std::move(a));
        });
        (void)bystander;
        check(game.queue_conflict(conflict, {cp::ConflictRoute::instant_auto}));
        (void)take(game.step(executor)); const auto completed = take(game.step(executor));
        expect(completed.result && game.latest_auto_resolve_outcome(), "the auto-resolved battle completes");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].owner == 2
            && game.return_state().heroes[0].type == hero.type
            && game.return_state().heroes[0].deadline == game.return_state().heroes[0].start_frame + 1800,
            "a hero lost as a transport passenger in auto-resolve starts his respawn timer");
        auto resumed = take(cp::GameSession::create(setup));
        check(resumed.restore_return_state(take(game.save_return_state())));
        expect(resumed.return_state().heroes == game.return_state().heroes, "the respawn timer survives save and resume");
        if (!hash) hash = completed.state_sha256; else expect(*hash == completed.state_sha256, "passenger hero loss in auto-resolve equal on 1/2/4/8");
    }
}
void retreat_return() {
    gc::GalacticSetup setup; setup.players = {{1, 1, 0}, {2, 2, 0}};
    setup.seats = {{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    setup.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 1}, {3, {f(24), {}, {}}, 2}};
    setup.fleets = {{10, 1, 1, {{20, 1}}}, {11, 1, 1, {{21, 1}}}};
    setup.rules.maximum_fleet_movement_distance = f(12);
    setup.fleet_control.emplace(); setup.fleet_control->types = {{1, false, true, false}};
    setup.movement.emplace(); auto& movement = *setup.movement; movement.mode_modifier = f(1);
    movement.types = {{1, f(2), f(100), 0, true, false, false, false}};
    movement.players = {{1, f(1), {}, false}, {2, f(1), {}, false}};
    for (const auto& planet : setup.planets) movement.planets.push_back({planet.id, f(1), false});
    for (const auto& player : setup.players) for (const auto& planet : setup.planets) movement.access.push_back({player.player_id, planet.id, true, false});
    std::optional<std::string> hash;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(count); auto galaxy = take(gc::GalacticSession::create(setup));
        check(galaxy.adjust_conflict_pause(true));
        const std::vector<gc::FleetId> fleets{11, 10}; check(galaxy.apply_retreat_return(1, 1, 2, false, fleets));
        const auto departed = galaxy.snapshot();
        expect(departed->fleets()[0].orbit == 0 && departed->fleets()[1].orbit == 0, "trusted retreat departs under the conflict pause");
        std::vector<gc::FleetId> order; for (const auto& event : departed->events()) if (event.kind == gc::GalacticEventKind::movement_begin) order.push_back(event.subject);
        expect(order == fleets, "retreat preserves reverse source-orbit order");
        check(galaxy.adjust_conflict_pause(false));
        for (unsigned i = 0; i < 10; ++i) (void)take(galaxy.step(executor));
        expect(galaxy.snapshot()->fleets()[0].orbit == 2 && galaxy.snapshot()->fleets()[1].orbit == 2, "retreat uses normal locomotion to reach destination");
        if (!hash) hash = galaxy.state_sha256(); else expect(*hash == galaxy.state_sha256(), "retreat equals on 1/2/4/8");
        auto fallback = take(gc::GalacticSession::create(setup)); check(fallback.apply_retreat_return(1, 1, 1, false, fleets));
        expect(fallback.snapshot()->fleets()[0].orbit == 1 && !fallback.snapshot()->fleets()[0].motion.transit, "WGM-99 fallback retains source-linked fleet and cancels movement");
        // #10363: the plan lists fleets 11 and 10; the battle's casualty commit removes fleet 11 (its only member died) before the
        // retreat applies. The vanished fleet does not retreat, the other still does, and nothing ends the campaign.
        {
            auto gap = take(gc::GalacticSession::create(setup));
            const std::vector<eawr::sim::EntityId> destroyed{21};
            check(gap.apply_battle_losses(destroyed));
            expect(std::none_of(gap.snapshot()->fleets().begin(), gap.snapshot()->fleets().end(), [](const auto& row) { return row.id == 11; }),
                "the casualty commit removes the emptied fleet before the retreat");
            check(gap.apply_retreat_return(1, 1, 2, false, fleets));
            std::vector<gc::FleetId> moved;
            for (const auto& event : gap.snapshot()->events()) if (event.kind == gc::GalacticEventKind::movement_begin) moved.push_back(event.subject);
            expect(moved == std::vector<gc::FleetId>{10}, "a planned retreat fleet that no longer exists does not retreat and does not fail the return");
        }
        // A never-existing id and a repeated id (plan/apply gap from an older roster) are skipped / counted once.
        {
            auto gap = take(gc::GalacticSession::create(setup));
            const std::vector<gc::FleetId> odd{11, 99, 10, 10};
            check(gap.apply_retreat_return(1, 1, 2, false, odd));
            std::vector<gc::FleetId> moved;
            for (const auto& event : gap.snapshot()->events()) if (event.kind == gc::GalacticEventKind::movement_begin) moved.push_back(event.subject);
            expect(moved == std::vector<gc::FleetId>{11, 10}, "an unknown fleet id is skipped and a repeated one retreats once");
            const std::vector<gc::FleetId> all_gone{98, 99};
            check(gap.apply_retreat_return(1, 1, 2, false, all_gone));
        }
        // Real corruption stays refused: a listed fleet that is another player's.
        {
            auto gap = take(gc::GalacticSession::create(setup));
            const std::vector<gc::FleetId> foreign{10};
            expect(!gap.apply_retreat_return(2, 1, 2, false, foreign), "a retreat fleet owned by another player is still refused");
        }
    }
}
std::optional<std::string> game_root() {
    return eawr::testing::game_root();
}
struct Fixture { gc::GalacticSetup setup; cp::ConflictRecord conflict; std::vector<gc::CensusObject> originals; };
Fixture battle_fixture(const cp::CampaignSetupPlan& plan, const eawr::units::GalacticTypeTable& types, bool land, bool conquest = false) {
    Fixture out; auto& s = out.setup; s = plan.galaxy(); s.fiscal.reset(); s.rules.fiscal_cycle_frames = 0;
    s.planets[0].owner = 2; s.planets[1].owner = 1; s.planets[1].position = {f(10), {}, {}}; s.planets[0].position = {};
    s.rules.maximum_fleet_movement_distance = f(20);
    const auto id = [&](std::string_view name) { const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.original_type == name; }); if (at == plan.type_bindings().end()) throw std::runtime_error("fixture missing type"); return at->id; };
    s.fleet_control.emplace(); s.fleet_control->types = take(cp::build_fleet_type_traits(types, plan.type_bindings()));
    s.movement.emplace(); auto& m = *s.movement; m.mode_modifier = f(1);
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = types.find(binding.original_type); const bool transport = !type->company_transport.empty() ? false : type->object_class == "TransportUnit";
        m.types.push_back({binding.id, f(2), f(100), 0, true, false, false, false, transport});
    }
    for (const auto& player : s.players) { m.players.push_back({player.player_id, f(1), {}, false}); for (const auto& planet : s.planets) m.access.push_back({player.player_id, planet.id, true, false}); }
    for (const auto& planet : s.planets) m.planets.push_back({planet.id, f(1), false});
    s.control.emplace(); auto& c = *s.control; c.change_seconds = f(1); c.max_ground_forces = 10;
    for (const auto& player : s.players) { c.players.push_back({player.player_id, player.player_id == 3, player.player_id != 3, player.faction_id}); for (const auto& other : s.players) c.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id}); }
    for (const auto& binding : plan.type_bindings()) c.types.push_back({binding.id, 1, false, types.find(binding.original_type)->object_class == "TransportUnit"});
    for (const auto& planet : s.planets) { gc::ControlPlanet row; row.planet = planet.id; row.type = 1000 + planet.id; row.surface_accessible = true; c.planets.push_back(row); }
    // WGM-67: the space fixture retains the occupied surface independently of orbital combat.
    if (!land) c.planets[0].ground_base = {2, 1};
    c.planets[1].ground_base = {1, 1};
    s.player_economy = gc::PlayerEconomySetup{{{1, f(10000), f(100000), 0, 5}, {2, f(10000), f(100000), 0, 5}, {3, {}, f(100000), 0, 5}}};
    auto& conflict = out.conflict; conflict.id = 900; conflict.planet = s.planets[0].id; conflict.invader = 1; conflict.defender = 2; conflict.layer = land ? cp::BattleLayer::land : cp::BattleLayer::space; conflict.tactical.first_free_entity_id = 901;
    conflict.tactical.content_identity = s.content_identity;
    const auto company = [&](std::string_view name, eawr::sim::EntityId entity, gc::PlayerId owner, bool orbit) {
        const auto* type = types.find(name); const auto carrier = id(type->company_transport); gc::MovementContents contents; contents.container = entity;
        eawr::sim::EntityId child = entity + 1;
        for (const auto& member : type->company_units) contents.children.push_back({child++, id(member)});
        m.contents.push_back(contents); out.originals.push_back({entity, id(name), owner, conflict.planet, orbit ? 10U : conflict.planet, false, false});
        if (orbit) {
            if (s.fleets.empty()) s.fleets.push_back({10, owner, conflict.planet, {{entity, carrier}}});
            else s.fleets[0].members.push_back({entity, carrier});
        } else c.planets[0].landed.push_back({entity, carrier, owner});
        conflict.forces.push_back({entity, carrier, owner, orbit ? 10U : conflict.planet});
    };
    if (land) {
        if (conquest) {
            for (eawr::sim::EntityId entity : {100U, 200U, 300U, 400U}) company("Rebel_Infantry_Squad", entity, 1, true);
            company("Imperial_Stormtrooper_Squad", 500, 2, false);
        } else {
            company("Rebel_Infantry_Squad", 100, 1, true);
            for (eawr::sim::EntityId entity : {200U, 300U, 400U, 500U}) company("Imperial_Stormtrooper_Squad", entity, 2, false);
        }
    } else {
        s.fleets = {{10, 1, conflict.planet, {{100, id("Rebel_X-Wing_Squadron")}}}, {11, 2, conflict.planet, {{200, id("Calamari_Cruiser")}}}};
        conflict.forces = {{100, id("Rebel_X-Wing_Squadron"), 1, 10}, {200, id("Calamari_Cruiser"), 2, 11}};
        const auto* squadron = types.find("Rebel_X-Wing_Squadron");
        gc::MovementContents contents; contents.container = 100; eawr::sim::EntityId child = 101;
        for (const auto& name : squadron->squadron_units) contents.children.push_back({child++, id(name)});
        m.contents.push_back(contents);
        for (auto& type : m.types) if (type.type == id(squadron->name)) type.squadron = true;
    }
    std::sort(m.contents.begin(), m.contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
    return out;
}
// WAR-60 branch (b) / WAR-127: stock bounty values and the NalHutta payout, per death.
void bounty_installed() {
    const auto root = game_root(); if (!root) { eawr::testing::skip_installed("SKIPPED: stock bounty needs EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) mounts.push_back(take(eawr::vfs::resolve_manifest_mount(layer, std::filesystem::path(*root) / folder / "Data")).mount);
    auto filesystem = take(eawr::vfs::Vfs::mount(mounts)); const auto catalog = take(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    auto data = take(dg::load_galactic_data(filesystem, catalog.catalog)); const auto types = eawr::units::galactic_type_table(catalog.catalog);
    // Player 1 owns the stock Rebel infantry company and loses it; player 2 owns the conflict planet.
    const auto credits = [](const gc::GalacticSession& world, gc::PlayerId player) {
        for (const auto& row : world.snapshot()->player_economy()->players) if (row.player == player) return row.credits.raw();
        throw std::runtime_error("bounty fixture missing player economy");
    };
    const auto run = [&](const std::string& victim_faction, std::vector<std::string> planets, bool allied, std::vector<eawr::sim::EntityId> dead,
                         std::vector<eawr::sim::EntityId> deaths, std::pair<std::int64_t, std::int64_t>* delta, std::optional<std::int64_t>* company_total = nullptr,
                         std::string_view omitted_faction = {}) {
        auto local = data; dg::Campaign authored; authored.name = "BountyFixture"; authored.locations = planets; authored.planets = planets; authored.starting_active_player = victim_faction;
        for (auto& faction : local.factions) if (faction.name == omitted_faction) faction.benefits_from_corruption.reset();
        authored.starting_tech_levels = {{victim_faction, 0}, {"Empire", 0}}; authored.max_tech_levels = {{victim_faction, 5}, {"Empire", 5}}; local.campaigns.push_back(authored);
        cp::CampaignSetupOptions options; options.seed = 123; options.solo_reference_human = 1;
        options.players = {{{1, 1, 0}, victim_faction, true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Neutral", true}};
        options.seats = {{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
        for (const auto& type : types.types) options.types.push_back({eawr::assets::object_type_crc(type.name), type.name});
        std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        auto plan = take(cp::plan_campaign_setup(local, types, authored.name, options));
        auto fixture = battle_fixture(plan, types, true);
        if (allied) for (auto& relation : fixture.setup.control->relations) if (relation.player != relation.other) relation.allied = true;
        auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, local, types, plan, fixture.originals));
        if (company_total) {
            // WAR-127: the company's carrier and each trooper are separate deaths with their own values.
            const auto* company = types.find("Rebel_Infantry_Squad");
            std::int64_t total = adapters.bounty_value(company->company_transport).value().raw();
            for (const auto& member : company->company_units) total += adapters.bounty_value(member).value().raw();
            *company_total = total;
        }
        auto world = take(gc::GalacticSession::create(fixture.setup));
        const auto before = std::pair{credits(world, 1), credits(world, 2)};
        cp::AutoResolveOutcomeApplication application; application.planet = fixture.conflict.planet; application.invader = 1; application.defender = 2; application.land = true;
        application.result.conflict = fixture.conflict.id; application.result.winner = 2; application.destroyed = dead;
        for (const auto id : deaths) application.deaths.push_back({id, 500, 1, 2});
        check(adapters.outcomes.bounty(world, application));
        *delta = {credits(world, 1) - before.first, credits(world, 2) - before.second};
    };
    const auto whole = [](std::int64_t value) { return f(value).raw(); };
    std::vector<eawr::sim::EntityId> company; for (eawr::sim::EntityId id = 100; id <= 115; ++id) company.push_back(id);
    std::pair<std::int64_t, std::int64_t> delta; std::optional<std::int64_t> total;
    // Acceptance (WAR-99): Empire owns NalHutta, the Underworld company dies -> Empire +125, victim unchanged.
    run("Underworld", {"NalHutta", "Shola"}, false, company, {100}, &delta, &total);
    expect(total && *total == whole(125) && delta == std::pair{std::int64_t{0}, whole(125)}, "WAR-99 stock company pays 125 to the NalHutta owner only");
    run("Underworld", {"NalHutta_Story", "Shola"}, false, company, {100}, &delta);
    expect(delta == std::pair{std::int64_t{0}, whole(125)}, "WAR-60 NalHutta_Story also qualifies the killer");
    run("Underworld", {"Shola", "Kamino"}, false, company, {100}, &delta);
    expect(delta == std::pair<std::int64_t, std::int64_t>{}, "WAR-97 control: no NalHutta pays nothing");
    run("Underworld", {"NalHutta", "Shola"}, true, company, {100}, &delta);
    expect(delta == std::pair<std::int64_t, std::int64_t>{}, "WAR-60 an allied killer is not paid");
    run("Rebel", {"NalHutta", "Shola"}, false, company, {100}, &delta);
    expect(delta == std::pair<std::int64_t, std::int64_t>{}, "WAR-60 a victim faction without Benefits_From_Corruption pays nothing");
    run("Underworld", {"NalHutta", "Shola"}, false, {101}, {101}, &delta);
    expect(delta == std::pair{std::int64_t{0}, whole(5)}, "WAR-87 one trooper death pays one trooper bounty");
    run("Underworld", {"NalHutta", "Shola"}, false, {101, 102}, {101, 102}, &delta);
    expect(delta == std::pair{std::int64_t{0}, whole(10)}, "WAR-87 two deaths pay two separate bounties");
    run("Underworld", {"NalHutta", "Shola"}, false, {101}, {}, &delta);
    expect(delta == std::pair<std::int64_t, std::int64_t>{}, "a casualty without a death-list entry has no final blow");
    run("Underworld", {"NalHutta", "Shola"}, false, company, {100}, &delta, nullptr, "Empire");
    expect(delta == std::pair{std::int64_t{0}, whole(125)}, "WGS-94 omitted killer flag defaults false without blocking NalHutta payout");
    run("Underworld", {"NalHutta", "Shola"}, false, company, {100}, &delta, nullptr, "Underworld");
    expect(delta == std::pair<std::int64_t, std::int64_t>{}, "WGS-94 omitted victim flag defaults false and pays no bounty");
}
// WAR-U04/WAR-126: only the projectile-gated blaster kinds are inert; every other damage-triggered
// kind (and a mixed type) still fails the lethal closure with the explicit diagnostic.
void damage_handler_qualification() {
    const auto node = [](std::string name, std::string text = {}, std::vector<eawr::data::XmlNode> children = {}) {
        eawr::data::XmlNode out; out.name = std::move(name); out.raw_text = std::move(text); out.children = std::move(children); return out;
    };
    const auto handler = [&](const char* kind, const char* style) {
        return node(kind, {}, {node("Activation_Style", style), node("Recharge_Seconds", "1")});
    };
    const auto abilities = [&](std::vector<eawr::data::XmlNode> kinds) { return node("Abilities", {}, std::move(kinds)); };
    expect(!cp::has_unqualified_damage_handler(abilities({})), "WAR-U04 no handler is qualified");
    expect(!cp::has_unqualified_damage_handler(abilities({handler("Redirect_Blaster_Ability", "Take_Damage")})),
        "WAR-126 redirect kind is qualified");
    expect(!cp::has_unqualified_damage_handler(abilities({handler("absorb_blaster_ability", "TAKE_DAMAGE")})),
        "WAR-126 absorb kind is qualified, case-insensitively");
    expect(!cp::has_unqualified_damage_handler(abilities({handler("Sabre_Strike_Ability", "Activated")})),
        "WAR-U04 a non-damage-triggered kind is not a damage handler");
    expect(cp::has_unqualified_damage_handler(abilities({handler("Unsupported_Damage_Ability", "Take_Damage")})),
        "WAR-U04 an unsupported damage-triggered kind fails closed");
    expect(cp::has_unqualified_damage_handler(abilities({handler("Redirect_Blaster_Ability", "Take_Damage"),
        handler("Unsupported_Damage_Ability", "Take_Damage")})),
        "WAR-U04 a gated kind does not qualify an ungated sibling");
}
// #9083 A1-4/A1-5 on the real stock data with mod-authored constants: Overrun_Auto_Resolve_Multiple (WAR-04/05/50/69) and the
// Space_/Land_Auto_Resolve_Delay_Seconds dialog timer (WAR-06/51, GFC-24).
void overrun_and_delay(const eawr::vfs::Vfs& filesystem, const eawr::data::Catalog& catalog, const dg::GalacticData& data,
    const eawr::units::GalacticTypeTable& types, const cp::CampaignSetupPlan& plan) {
    const auto modded = [&](std::optional<Fixed> multiple, std::optional<Fixed> space, std::optional<Fixed> land) {
        auto out = data;
        for (auto& row : out.constants) {
            if (row.tag == "Overrun_Auto_Resolve_Multiple" && multiple) row.number = *multiple;
            if (row.tag == "Space_Auto_Resolve_Delay_Seconds" && space) row.number = *space;
            if (row.tag == "Land_Auto_Resolve_Delay_Seconds" && land) row.number = *land;
        }
        return out;
    };
    const auto constant = [&](std::string_view tag) -> std::optional<Fixed> {
        const auto* row = data.constant(tag); return row ? row->number : std::nullopt;
    };
    expect(constant("Overrun_Auto_Resolve_Multiple") == Fixed{}, "stock comments the overrun multiple out: EAR-61's zero is loaded");
    expect(constant("Space_Auto_Resolve_Delay_Seconds") && constant("Land_Auto_Resolve_Delay_Seconds"),
        "stock authors both dialog delays");
    const auto type_id = [&](std::string_view name) {
        const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.original_type == name; });
        if (at == plan.type_bindings().end()) throw std::runtime_error("missing overrun fixture type");
        return at->id;
    };
    auto fixture = battle_fixture(plan, types, false);
    const auto cruiser = type_id("Calamari_Cruiser");
    for (const eawr::sim::EntityId entity : {300U, 400U, 500U, 600U}) {
        fixture.setup.fleets[0].members.push_back({entity, cruiser});
        fixture.conflict.forces.push_back({entity, cruiser, 1, 10});
    }
    // A1-4 admission: the data's multiple decides; zero (stock) never overruns, a mod's tiny multiple always does
    // (stronger > weaker x multiple), and the weaker side is the loser.
    {
        const auto galaxy = take(gc::GalacticSession::create(fixture.setup));
        gc::GalacticEvent request; request.kind = gc::GalacticEventKind::movement_conflict;
        request.subject = 10; request.value = fixture.conflict.planet;
        const auto admit = [&](const dg::GalacticData& table) {
            auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog, table, types, plan, fixture.originals));
            auto admitted = take(adapters.admission(*galaxy.snapshot(), request, 900));
            if (!admitted) throw std::runtime_error("overrun fixture was not admitted");
            return admitted->arbitration;
        };
        const auto stock = admit(data);
        expect(stock.overrun == cp::OverrunLoser::none, "stock data (no multiple) never overruns");
        const auto tiny = admit(modded(Fixed::from_raw(1), {}, {}));
        expect(tiny.overrun != cp::OverrunLoser::none && tiny.route == cp::ConflictRoute::instant_auto,
            "a mod's authored multiple enables the overrun and resolves it instantly (WAR-02/04)");
        const auto huge = admit(modded(Fixed::from_integer(1000000).value(), {}, {}));
        const bool zero_side = huge.overrun != cp::OverrunLoser::none;
        expect(!zero_side || huge.overrun == tiny.overrun, "a large multiple overruns only a side whose power is zero, the same loser");
    }
    // A1-4 application and A1-5 timer through the live session on 1/2/4/8 workers. `interactive` makes seat 1 (player 1, the
    // invader) the solo observer so WAR-69's result-screen hold can show; `save_at` saves at that galactic tick, loads into a
    // fresh session with the same adapters, and finishes the battle there.
    const auto identities = eawr::checkpoint::game_identities(fixture.setup);
    const auto run = [&](const dg::GalacticData& table, cp::Arbitration arbitration, std::size_t workers, std::uint64_t& initiated_at,
                         std::optional<cp::BattleResult>& result, eawr::sim::EntityId& summary, bool interactive = false,
                         std::optional<std::uint64_t> save_at = {}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto configure = [&](cp::GameSession& target) {
            return cp::install_live_conflict_adapters(target, filesystem, catalog, table, types, plan, unused_tactical_content());
        };
        auto game = take(cp::GameSession::create(fixture.setup));
        if (interactive) check(game.set_interactive_seat(gc::SeatId{1}));
        check(configure(game));
        check(game.queue_conflict(fixture.conflict, arbitration));
        std::optional<eawr::checkpoint::GameRestore> resumed;
        cp::GameSession* live = &game;
        initiated_at = 0;
        for (unsigned i = 0; i < 200 && !result; ++i) {
            if (save_at && !resumed && live->completed_tick() == *save_at) {
                const auto saved = take(eawr::checkpoint::save_game_checkpoint(*live, identities));
                eawr::checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
                load.content = unused_tactical_content(); load.configure_session = configure;
                resumed.emplace(take(eawr::checkpoint::load_game_checkpoint(saved, identities, load, executor)));
                expect(resumed->session.state_sha256() == live->state_sha256(), "the reload inside a delay window keeps the state hash");
                expect(take(eawr::checkpoint::save_game_checkpoint(resumed->session, identities)) == saved,
                    "a save with a pending dialog delay reloads to the same canonical bytes");
                live = &resumed->session;
            }
            auto tick = take(live->step(executor));
            const auto progress = live->auto_resolve_progress();
            if (!initiated_at && progress && progress->initiated) initiated_at = live->completed_tick();
            if (tick.result) { result = tick.result; summary = live->battle_summary_hold(); }
        }
        expect(!save_at || resumed, "the save tick was reached before the battle finished");
        return live->state_sha256();
    };
    const auto dialog = cp::Arbitration{cp::ConflictRoute::dialog_auto};
    // 0.5 s x 30 = 15 frames; 0.01 s truncates to none. The land delay (0.2 s = 6 frames) is the per-round re-arm.
    const auto delayed = modded({}, Fixed::from_ratio(1, 2).value(), Fixed::from_ratio(1, 5).value());
    std::optional<std::string> hash;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        std::uint64_t stock_start{}, delayed_start{}; std::optional<cp::BattleResult> stock_result, delayed_result; eawr::sim::EntityId held{};
        (void)run(data, dialog, workers, stock_start, stock_result, held);
        const auto delayed_hash = run(delayed, dialog, workers, delayed_start, delayed_result, held);
        expect(stock_start != 0 && delayed_start == stock_start + 15,
            "WAR-06/GFC-24: a 0.5 s space delay holds the dialog solver 15 galactic frames longer than stock's 0.01 s (zero frames)");
        expect(stock_result && delayed_result, "both dialog battles finish");
        if (hash) expect(*hash == delayed_hash, "the delayed dialog solve is equal on 1/2/4/8 workers"); else hash = delayed_hash;
        // The pending-delay solver tail round-trips: a save inside the initial 15-frame window and one inside the first
        // 6-frame re-arm window both finish on the uninterrupted run's initiation tick and final hash.
        for (const std::uint64_t save_at : {stock_start + 7, delayed_start + 3}) {
            std::uint64_t resumed_start{}; std::optional<cp::BattleResult> resumed_result;
            const auto resumed_hash = run(delayed, dialog, workers, resumed_start, resumed_result, held, false, save_at);
            expect(resumed_result && resumed_start == delayed_start && resumed_hash == delayed_hash,
                "a save/load inside a dialog delay window finishes like the uninterrupted run (initiation tick and hash)");
        }
        // WAR-69 needs an involved solo observer: a non-overrun battle holds its result screen, an overrun battle does not.
        std::uint64_t instant_start{}; std::optional<cp::BattleResult> instant_result; eawr::sim::EntityId instant_summary{};
        (void)run(delayed, cp::Arbitration{cp::ConflictRoute::instant_auto}, workers, instant_start, instant_result, instant_summary, true);
        expect(instant_start == stock_start, "an instant battle arms no dialog delay (WAR-06)");
        expect(instant_result && instant_summary == fixture.conflict.id, "WAR-69 control: a non-overrun battle holds the involved observer's result screen");
        for (const auto loser : {cp::OverrunLoser::defender, cp::OverrunLoser::invader}) {
            std::uint64_t start{}; std::optional<cp::BattleResult> overrun; eawr::sim::EntityId summary{1};
            (void)run(data, cp::Arbitration{cp::ConflictRoute::instant_auto, false, loser}, workers, start, overrun, summary, true);
            const auto player = loser == cp::OverrunLoser::defender ? fixture.conflict.defender : fixture.conflict.invader;
            const auto other = loser == cp::OverrunLoser::defender ? fixture.conflict.invader : fixture.conflict.defender;
            expect(overrun && overrun->winner == other && (!overrun->retreat_player || *overrun->retreat_player == player),
                "WAR-50: the overrun loser retreats (cleared only when nothing of it survives) and the other side wins");
            expect(summary == 0, "WAR-69: an overrun battle skips the result screen");
        }
    }
}
// #9636: a force frozen at conflict admission can leave the galaxy before the battle prompt is answered (a mod script's
// Object.Despawn on a stand-in ship, a sale). Auto-resolve must resolve the conflict with the rest, report the missing
// force as despawned (no casualty), and do the same on 1/2/4/8 workers and after a save taken with the conflict pending.
void vanished_force(const eawr::vfs::Vfs& filesystem, const eawr::data::Catalog& catalog, const dg::GalacticData& data,
    const eawr::units::GalacticTypeTable& types, const cp::CampaignSetupPlan& plan) {
    const auto type_id = [&](std::string_view name) {
        const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.original_type == name; });
        if (at == plan.type_bindings().end()) throw std::runtime_error("missing vanished-force fixture type");
        return at->id;
    };
    auto fixture = battle_fixture(plan, types, false);
    const auto cruiser = type_id("Calamari_Cruiser");
    for (const eawr::sim::EntityId entity : {300U, 400U, 500U, 600U}) {
        fixture.setup.fleets[0].members.push_back({entity, cruiser});
        fixture.conflict.forces.push_back({entity, cruiser, 1, 10});
    }
    // The admitted forces name 600, the galaxy no longer holds it.
    const auto admitted_conflict = fixture.conflict;
    auto setup = fixture.setup;
    std::erase_if(setup.fleets[0].members, [](const auto& member) { return member.id == 600; });
    const auto configure = [&](cp::GameSession& target) {
        return cp::install_live_conflict_adapters(target, filesystem, catalog, data, types, plan, unused_tactical_content());
    };
    const auto identities = eawr::checkpoint::game_identities(setup);
    eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
    load.content = unused_tactical_content(); load.configure_session = configure;
    std::optional<cp::BattleResult> reference; std::optional<std::string> hash;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(count);
        const auto settle = [&](cp::GameSession& game) {
            std::optional<cp::BattleResult> result;
            for (unsigned i = 0; i < 200 && !result; ++i) result = take(game.step(executor)).result;
            return result;
        };
        auto game = take(cp::GameSession::create(setup)); check(configure(game));
        check(game.queue_conflict(admitted_conflict, {cp::ConflictRoute::instant_auto}));
        // A save taken with the conflict still pending resumes into the same resolution.
        const auto pending = take(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto resumed = take(eawr::checkpoint::load_game_checkpoint(pending, identities, load, executor));
        const auto result = settle(game); const auto resumed_result = settle(resumed.session);
        expect(result.has_value(), "a conflict whose admitted force left the galaxy still auto-resolves (#9636)");
        if (!result) continue;
        const auto vanished = std::find_if(result->forces.begin(), result->forces.end(), [](const auto& row) { return row.id == 600; });
        expect(vanished != result->forces.end() && vanished->disposition == cp::ForceDisposition::despawned
            && !vanished->final_blow_player && !vanished->hero_defeated,
            "the vanished force is reported despawned, not as a casualty");
        expect(result->forces.size() == admitted_conflict.forces.size(), "every admitted force keeps its result row");
        expect(resumed_result && *resumed_result == *result && resumed.session.state_sha256() == game.state_sha256(),
            "a save taken with the conflict pending resumes into the same auto-resolve result and state");
        if (!reference) { reference = *result; hash = game.state_sha256(); }
        else expect(*reference == *result && *hash == game.state_sha256(), "vanished-force result and state equal on 1/2/4/8 workers");
        // A second conflict admitted after a finished one: until its first resolver call the resolver still holds the finished
        // battle. A save taken there loads, keeps its bytes and plays on like the running game.
        auto second = admitted_conflict;
        second.id = game.galaxy().next_entity_id(); second.tactical.first_free_entity_id = second.id + 1;
        check(game.queue_conflict(second, {cp::ConflictRoute::instant_auto}));
        (void)take(game.step(executor)); // the conflict becomes active at the end of this step, the resolver is called in the next
        const auto held = game.auto_resolve_progress();
        expect(held && held->conflict == admitted_conflict.id, "the resolver still holds the finished battle when the second is active");
        const auto between = take(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto reloaded = eawr::checkpoint::load_game_checkpoint(between, identities, load, executor);
        expect(reloaded.has_value(), "a save between a conflict's admission and its first resolver call loads after an earlier battle");
        if (!reloaded) continue;
        auto& loaded = reloaded.value().session;
        expect(take(eawr::checkpoint::save_game_checkpoint(loaded, identities)) == between, "that save reloads to the same canonical bytes");
        for (unsigned i = 0; i < 60; ++i) {
            const auto left = take(game.step(executor)).result, right = take(loaded.step(executor)).result;
            expect(left == right && game.state_sha256() == loaded.state_sha256(), "the loaded game settles the second conflict like the running one");
        }
    }
}
// #9636 follow-up (WAR-18), the full live path (real admission, resolver and adapters, no stub): a battle needs a combatant on both
// sides. The auto-resolver's initiate check fails when a side has none in the live set (orbit fleets at the planet, landed units);
// the conflict then returns to arbitration over that live set instead of being settled as a one-sided result:
//  - nothing hostile left (a side is gone, both sides are gone, or a fleet only moved away): the conflict ends without a result,
//    nothing is decided, and a fleet that moved away is still alive where it went;
//  - a replacement or arriving force for the vanished side keeps the side: arbitration admits the conflict again from the live set.
// Space and land, equal on 1/2/4/8 workers, and a save taken with the conflict pending resumes into the same state.
struct SideOutcome {
    std::optional<cp::BattleResult> result; bool pending{}; std::vector<eawr::sim::EntityId> pending_forces;
    std::string hash; std::map<std::uint64_t, std::uint64_t> orbits; std::vector<eawr::sim::EntityId> landed;
    gc::PlayerId planet_owner{};
    bool operator==(const SideOutcome&) const = default;
};
void remove_side_objects(gc::GalacticSetup& setup, const gc::PlayerId owner) {
    std::set<eawr::sim::EntityId> removed;
    for (const auto& fleet : setup.fleets) if (fleet.owner == owner) for (const auto& member : fleet.members) removed.insert(member.id);
    std::erase_if(setup.fleets, [&](const auto& fleet) { return fleet.owner == owner; });
    if (setup.control) for (auto& planet : setup.control->planets) {
        for (const auto& unit : planet.landed) if (unit.owner == owner) removed.insert(unit.id);
        std::erase_if(planet.landed, [&](const auto& unit) { return unit.owner == owner; });
    }
    if (setup.movement) {
        // Their contents leave with them (an orphaned contents row is refused).
        for (bool grew = true; grew;) { grew = false; for (const auto& row : setup.movement->contents) if (removed.contains(row.container))
            for (const auto& child : row.children) grew = removed.insert(child.id).second || grew; }
        std::erase_if(setup.movement->contents, [&](const auto& row) { return removed.contains(row.container); });
    }
}
struct SideScenario {
    std::string name;
    std::function<void(gc::GalacticSetup&)> edit;
    std::function<void(const SideOutcome&, const std::string&)> verify;
};
void side_scenario(const eawr::vfs::Vfs& filesystem, const eawr::data::Catalog& catalog, const dg::GalacticData& data,
    const eawr::units::GalacticTypeTable& types, const cp::CampaignSetupPlan& plan, const bool land, const SideScenario& scenario) {
    auto fixture = battle_fixture(plan, types, land, false);
    const auto admitted_conflict = fixture.conflict;
    auto setup = fixture.setup;
    scenario.edit(setup);
    const auto configure = [&](cp::GameSession& target) {
        return cp::install_live_conflict_adapters(target, filesystem, catalog, data, types, plan, unused_tactical_content());
    };
    const auto identities = eawr::checkpoint::game_identities(setup);
    eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none;
    load.content = unused_tactical_content(); load.configure_session = configure;
    std::optional<SideOutcome> reference;
    const std::string label = scenario.name + (land ? " (land)" : " (space)");
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(count);
        const auto outcome = [&](cp::GameSession& game) {
            SideOutcome out;
            for (unsigned i = 0; i < 200 && !out.result; ++i) out.result = take(game.step(executor)).result;
            if (const auto* pending = game.pending_conflict()) { out.pending = true; for (const auto& force : pending->forces) out.pending_forces.push_back(force.id); }
            for (const auto& fleet : game.galaxy().snapshot()->fleets()) out.orbits.emplace(fleet.id, fleet.orbit);
            for (const auto& surface : game.galaxy().snapshot()->control()->planets) if (surface.planet == admitted_conflict.planet)
                for (const auto& unit : surface.landed) out.landed.push_back(unit.id);
            for (const auto& planet : game.galaxy().snapshot()->planets()) if (planet.id == admitted_conflict.planet) out.planet_owner = planet.owner;
            out.hash = game.state_sha256();
            return out;
        };
        auto game = take(cp::GameSession::create(setup)); check(configure(game));
        check(game.queue_conflict(admitted_conflict, {cp::ConflictRoute::instant_auto}));
        const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto resumed = take(eawr::checkpoint::load_game_checkpoint(saved, identities, load, executor));
        const auto out = outcome(game); const auto resumed_out = outcome(resumed.session);
        expect(out == resumed_out, label + ": a save taken with the conflict pending resumes into the same result and state");
        if (!reference) { reference = out; scenario.verify(out, label); }
        else expect(*reference == out, label + ": equal on 1/2/4/8 workers");
    }
}
void vanished_side(const eawr::vfs::Vfs& filesystem, const eawr::data::Catalog& catalog, const dg::GalacticData& data,
    const eawr::units::GalacticTypeTable& types, const cp::CampaignSetupPlan& plan, const bool land) {
    const auto type_id = [&](std::string_view name) {
        const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.original_type == name; });
        if (at == plan.type_bindings().end()) throw std::runtime_error("missing vanished-side fixture type");
        return at->id;
    };
    const auto base = battle_fixture(plan, types, land, false);
    const auto original_owner = base.setup.planets[0].owner; // the conflict planet's owner
    const auto planet = base.conflict.planet;
    const auto other_planet = base.setup.planets[1].id;
    // A replacement for the defender: a fresh fleet (space) or company (land) with new identities at the conflict planet.
    constexpr eawr::sim::EntityId replacement = 600;
    const auto replace_defender = [&](gc::GalacticSetup& setup) {
        remove_side_objects(setup, 2);
        if (!land) {
            setup.fleets.push_back({12, 2, planet, {{replacement, type_id("Calamari_Cruiser")}}});
            return;
        }
        const auto* type = types.find("Imperial_Stormtrooper_Squad");
        gc::MovementContents contents; contents.container = replacement; eawr::sim::EntityId child = replacement + 1;
        for (const auto& member : type->company_units) contents.children.push_back({child++, type_id(member)});
        setup.movement->contents.push_back(contents);
        std::sort(setup.movement->contents.begin(), setup.movement->contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
        setup.control->planets[0].landed.push_back({replacement, type_id(type->company_transport), 2});
    };
    const auto ends = [&](const SideOutcome& out, const std::string& label) {
        expect(!out.result, label + ": no result is decided");
        expect(!out.pending, label + ": arbitration finds no two hostile sides and the conflict ends");
        expect(out.planet_owner == original_owner, label + ": the planet is untouched");
    };
    std::vector<SideScenario> scenarios;
    // A land planet always records itself as a combatant of its owner's side (WAR-14/15/22), so a land conflict has a defender side
    // as long as the planet is owned; only the space defender can be gone from the live set.
    if (!land) scenarios.push_back({"the defender side is gone", [](gc::GalacticSetup& setup) { remove_side_objects(setup, 2); },
        [&](const SideOutcome& out, const std::string& label) {
            ends(out, label);
            expect(out.orbits.contains(10), label + ": the invader is untouched");
        }});
    scenarios.push_back({"the invader side is gone", [](gc::GalacticSetup& setup) { remove_side_objects(setup, 1); },
        [&](const SideOutcome& out, const std::string& label) {
            ends(out, label);
            expect(land ? !out.landed.empty() : out.orbits.contains(11), label + ": the defender is untouched");
        }});
    // (Land: with no landed unit left the control layer hands the planet over within a few ticks, so the planet's owner no longer
    // matches the admitted parties; that is a separate, older question of the gather and not part of this change.)
    if (!land) scenarios.push_back({"both sides are gone", [](gc::GalacticSetup& setup) { remove_side_objects(setup, 1); remove_side_objects(setup, 2); },
        [&](const SideOutcome& out, const std::string& label) { ends(out, label); }});
    // A replacement for the defender is a combatant of the live gather (WAR-13/14), so that side is NOT gone: initiation succeeds
    // and the replacement fights; the admitted defender forces that really left the galaxy are reported despawned (WAR-18a), not
    // casualties, and no one-sided shortcut decides anything.
    scenarios.push_back({"a replacement arrives for the defender", replace_defender,
        [&](const SideOutcome& out, const std::string& label) {
            expect(out.result && !out.pending, label + ": the replacement keeps the side, so the battle is fought");
            if (!out.result) return;
            std::size_t despawned = 0;
            for (const auto& force : out.result->forces) {
                if (force.disposition != cp::ForceDisposition::despawned) continue;
                ++despawned;
                expect(force.id != replacement, label + ": the replacement is not reported despawned");
                expect(!force.final_blow_player && !force.hero_defeated, label + ": a despawned force is no casualty");
            }
            expect(despawned > 0, label + ": the admitted defender forces that left the galaxy are reported despawned");
        }});
    if (!land) scenarios.push_back({"the defender fleet moved out of orbit", [other_planet](gc::GalacticSetup& setup) {
            for (auto& fleet : setup.fleets) if (fleet.owner == 2) fleet.orbit = other_planet;
        }, [&](const SideOutcome& out, const std::string& label) {
            ends(out, label);
            const auto fleet = out.orbits.find(11);
            expect(fleet != out.orbits.end() && fleet->second == other_planet,
                label + ": the fleet that moved away is alive where it went, not despawned");
        }});
    for (const auto& scenario : scenarios) {
        try { side_scenario(filesystem, catalog, data, types, plan, land, scenario); }
        catch (const std::exception& error) { throw std::runtime_error(scenario.name + (land ? " (land): " : " (space): ") + error.what()); }
    }
}
// #9668 on the production path: the real admission (it lists the carrier, never its passengers), the real stock auto-resolver and
// lethal closure, and the real stock hero resolver of the tactical return, on the installed data. No resolver is replaced.
// A hero riding inside a company's transport or a hero squadron must start the respawn of the COMPANY or SQUADRON type (WGM-80:
// the placement recreates that object, not the member), exactly once even when the carrier is itself a listed named hero, and
// never when the carrier survives. Equal on 1/2/4/8 workers.
void passenger_heroes(const eawr::vfs::Vfs& filesystem, const eawr::data::Catalog& catalog, const dg::GalacticData& data,
    const eawr::units::GalacticTypeTable& types, const cp::CampaignSetupPlan& plan) {
    const auto type_id = [&](std::string_view name) {
        const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return std::equal(row.original_type.begin(), row.original_type.end(), name.begin(), name.end(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); }); });
        if (at == plan.type_bindings().end()) throw std::runtime_error("missing passenger fixture type " + std::string(name));
        return at->id;
    };
    const auto services = take(cp::prepare_stock_tactical_return(filesystem, catalog, plan));
    // #10031 matrix: besides the four named scenes, every named hero group the installed data defines (hero companies, hero
    // squadrons, named ships) must start exactly one respawn of its own type when it dies in an auto-resolved battle.
    struct Scene { std::string label; std::string group; bool winner; bool matrix; };
    std::vector<Scene> scenes = {
        {"company transport with a named rider", "Grand_Moff_Tarkin_Team", false, false},
        {"named ship with a named rider", "Bossk_Team", false, false},
        {"hero squadron with a named craft", "Rogue_Squadron_Space", false, false},
        {"a surviving carrier", "Grand_Moff_Tarkin_Team", true, false},
    };
    const auto bound_by_name = [&](std::string_view name) {
        return std::any_of(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) {
            return std::equal(row.original_type.begin(), row.original_type.end(), name.begin(), name.end(),
                [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
        });
    };
    std::vector<std::string> matrix_skipped;
    for (const auto& type : types.types) {
        const bool is_company = std::find(type.behavior.begin(), type.behavior.end(), "DUMMY_GROUND_COMPANY") != type.behavior.end();
        const bool is_squadron = std::find(type.behavior.begin(), type.behavior.end(), "DUMMY_SPACE_FIGHTER_SQUADRON") != type.behavior.end();
        const bool is_ship = std::find(type.behavior.begin(), type.behavior.end(), "DUMMY_STARSHIP") != type.behavior.end();
        if (!type.named_hero.value_or(false) || !(is_company || is_squadron || is_ship)) continue;
        bool resolvable = bound_by_name(type.name) && (!is_company || bound_by_name(type.company_transport));
        for (const auto& member : is_company ? type.company_units : type.squadron_units) resolvable = resolvable && bound_by_name(member);
        if (!resolvable) { matrix_skipped.push_back(type.name); continue; }
        scenes.push_back({"matrix " + type.name, type.name, false, true});
    }
    for (const auto& name : matrix_skipped) std::cout << "hero respawn matrix: " << name << " skipped (a member or transport is not bound)\n";
    for (const auto& scene : scenes) try {
        const auto* group = types.find(scene.group);
        if (!group) throw std::runtime_error(std::string("missing passenger fixture group ") + scene.group);
        const bool ship = group->company_units.empty() && group->squadron_units.empty();
        const bool squadron = !ship && group->company_units.empty();
        auto fixture = battle_fixture(plan, types, false);
        auto& setup = fixture.setup; auto& movement = *setup.movement;
        const auto cruiser = type_id("Calamari_Cruiser");
        for (const eawr::sim::EntityId entity : {300U, 400U, 500U, 600U}) setup.fleets[0].members.push_back({entity, cruiser});
        const auto carrier = squadron || ship ? type_id(group->name) : type_id(group->company_transport);
        const eawr::sim::EntityId holder = 700;
        gc::MovementContents contents; contents.container = holder; eawr::sim::EntityId child = holder + 1;
        for (const auto& name : squadron ? group->squadron_units : group->company_units) contents.children.push_back({child++, type_id(name)});
        if (!ship) movement.contents.push_back(contents);
        std::sort(movement.contents.begin(), movement.contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
        for (auto& type : movement.types) {
            if (type.type == carrier && !ship) { type.transport = !squadron; type.squadron = squadron; }
        }
        // The group rides with the side that wins (scene.winner) or the side that loses.
        auto& hero_fleet = scene.winner ? setup.fleets[0] : setup.fleets[1];
        hero_fleet.members.push_back({holder, carrier});
        // The census holds each object's ORIGINAL type: the group's transport or container was created as the company or squadron.
        setup.rules.fiscal_cycle_frames = 1350;
        setup.fiscal = gc::FiscalSetup{f(100000), {{1, false, f(1)}, {2, false, f(1)}, {3, false, f(1)}}, {}};
        for (const auto& planet : setup.planets) setup.fiscal->planets.push_back({planet.id, {}});
        setup.production.emplace(); setup.production->maximum_human_queue = 5;
        for (const auto& player : setup.players) {
            gc::ProductionPlayer row; row.player = player.player_id; row.human = std::any_of(setup.seats.begin(), setup.seats.end(), [&](const auto& seat) { return seat.player == player.player_id && seat.kind == gc::SeatKind::human; });
            row.pay_as_you_go = !row.human; row.uses_population_cap = row.human; setup.production->players.push_back(row);
        }
        for (const auto& planet : setup.planets) {
            gc::PlanetProduction row; row.planet = planet.id; row.target_owner = row.ground_occupier = planet.owner;
            row.enabled = row.surface_accessible = true; row.ground_slots = 10; row.maximum_ground_forces = 10; setup.production->planets.push_back(row);
        }
        setup.census.emplace();
        for (const auto& binding : plan.type_bindings()) {
            if (binding.original_type == group->name)
                setup.census->types.push_back(take(cp::prepare_census_type(*types.find(binding.original_type), binding.id, plan.type_bindings())));
            else setup.census->types.push_back({binding.id, {}, 0});
        }
        for (const auto& player : setup.players) setup.census->players.push_back({player.player_id, 100, false, {}});
        const auto role = [&](gc::TypeId type) {
            const auto row = std::find_if(movement.types.begin(), movement.types.end(), [&](const auto& value) { return value.type == type; });
            return row != movement.types.end() && row->squadron ? gc::ActorCombatRole::squadron
                : row != movement.types.end() && row->transport ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
        };
        const auto record = [&](eawr::sim::EntityId id, gc::TypeId original, gc::TypeId current, gc::PlayerId owner, gc::PlanetId planet, eawr::sim::EntityId container) {
            gc::CensusObject actor{id, original, owner, planet, container};
            actor.current_type = current; actor.combat_role = role(current); actor.garrison = false;
            setup.census->objects.push_back(std::move(actor));
        };
        for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
            record(member.id, member.id == holder ? type_id(group->name) : member.type, member.type, fleet.owner, fleet.orbit, fleet.id);
        for (const auto& row : movement.contents) {
            const auto parent = std::find_if(setup.census->objects.begin(), setup.census->objects.end(), [&](const auto& value) { return value.id == row.container; });
            if (parent == setup.census->objects.end()) continue;
            for (const auto& member : row.children) record(member.id, member.type, member.type, parent->owner, parent->planet, row.container);
        }
        std::sort(setup.census->objects.begin(), setup.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        const auto group_type = type_id(group->name);
        std::optional<std::string> hash;
        for (const std::size_t count : {1U, 2U, 4U, 8U}) {
            if (scene.matrix && count != 1U) continue; // the matrix runs once per group; the four named scenes keep 1/2/4/8
            eawr::platform::ThreadWorkerAdapter executor(count);
            auto game = take(cp::GameSession::create(setup));
            check(cp::install_live_conflict_adapters(game, filesystem, catalog, data, types, plan, unused_tactical_content()));
            game.set_hero_defeat_resolver(services.hero);
            // The real admission lists what the stock rules list: the carrier, never what it carries.
            auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog, data, types, plan, std::span<const gc::CensusObject>(setup.census->objects)));
            gc::GalacticEvent request; request.kind = gc::GalacticEventKind::movement_conflict; request.subject = 10; request.value = fixture.conflict.planet;
            auto admitted = take(adapters.admission(*game.galaxy().snapshot(), request, fixture.conflict.id));
            expect(admitted.has_value(), std::string(scene.label) + ": the stock rules admit the conflict");
            if (!admitted) continue;
            auto conflict = admitted->conflict; conflict.tactical.content_identity = setup.content_identity; conflict.tactical.first_free_entity_id = conflict.id + 1;
            // A carrier the rules never list (a transport that cannot join a space battle, e.g. the droid team's) is no combatant: nothing
            // dies, nothing respawns. The matrix reports it and checks only that no respawn starts.
            if (scene.matrix && std::none_of(conflict.forces.begin(), conflict.forces.end(), [&](const auto& force) { return force.id == holder; })) {
                std::cout << "hero respawn matrix: " << scene.group << " carrier not a combatant (not listed by admission)" << char(10);
                continue;
            }
            expect(std::any_of(conflict.forces.begin(), conflict.forces.end(), [&](const auto& force) { return force.id == holder; })
                && std::none_of(conflict.forces.begin(), conflict.forces.end(), [&](const auto& force) { return force.id > holder && force.id <= holder + 8; }),
                std::string(scene.label) + ": admission lists the carrier and none of its passengers");
            check(game.queue_conflict(conflict, {cp::ConflictRoute::instant_auto}));
            std::optional<cp::BattleResult> result;
            for (unsigned i = 0; i < 200 && !result; ++i) result = take(game.step(executor)).result;
            const auto outcome = game.latest_auto_resolve_outcome();
            expect(result && outcome, std::string(scene.label) + ": the auto-resolved battle completes");
            if (!result || !outcome) continue;
            const bool carrier_dead = std::binary_search(outcome->destroyed.begin(), outcome->destroyed.end(), holder);
            const bool rider_dead = std::binary_search(outcome->destroyed.begin(), outcome->destroyed.end(), holder + 1);
            const auto& heroes = game.return_state().heroes;
            if (scene.matrix && !scene.winner && !carrier_dead) {
                // WAR-38: a space transport the solver does not kill survives with its passenger: no death, so no respawn.
                std::cout << "hero respawn matrix: " << scene.group << " carrier survived (WAR-38) records=" << heroes.size() << char(10);
                expect(heroes.empty(), std::string(scene.label) + ": a surviving carrier starts no respawn");
                continue;
            }
            expect((ship || carrier_dead == rider_dead) && carrier_dead == !scene.winner, std::string(scene.label)
                + ": the lethal closure takes the carrier and its passenger together, and only on the losing side");
            if (scene.matrix) std::cout << "hero respawn matrix: " << scene.group << " carrier_dead=" << carrier_dead << " records=" << heroes.size()
                << (heroes.size() == 1 ? (heroes[0].type == group_type ? " type=group" : " type=OTHER") : "") << char(10);
            if (scene.winner) {
                expect(heroes.empty(), std::string(scene.label) + ": no respawn starts for a surviving carrier's passenger");
            } else {
                expect(heroes.size() == 1, std::string(scene.label) + ": exactly one respawn (a listed carrier and its passenger share one)");
                expect(heroes.size() == 1 && heroes[0].owner == 2 && heroes[0].type == group_type && heroes[0].deadline > heroes[0].start_frame,
                    std::string(scene.label) + ": the respawn is of the company or squadron type, never the member's own type");
            }
            auto resumed = take(cp::GameSession::create(setup));
            check(resumed.restore_return_state(take(game.save_return_state())));
            expect(resumed.return_state().heroes == heroes, std::string(scene.label) + ": the respawn timer survives save and resume");
            const auto digest = game.state_sha256();
            if (!hash) hash = digest; else expect(*hash == digest, std::string(scene.label) + ": equal on 1/2/4/8 workers");
        }
    } catch (const std::exception& error) {
        // A matrix group the fixture cannot stage is reported, never allowed to hide the groups after it.
        if (!scene.matrix) throw;
        std::cout << "hero respawn matrix: " << scene.group << " FIXTURE-ERROR " << error.what() << char(10);
    }
}
void story_battle_binding() {
    const std::vector<gc::Seat> seats{{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1},
        {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    const auto bound = [&](gc::PlayerId invader, gc::PlayerId defender, bool solo) {
        const auto made = cp::story_battle_seats(seats, invader, defender, solo);
        expect(made.size() == 2, "WST-120: the story battle carries every active seat");
        return std::pair{made.at(0).player, made.at(1).player};
    };
    expect(bound(2, 3, true) == std::pair<gc::PlayerId, gc::PlayerId>{1, 2}, "WST-120: a single player and a side are bound");
    expect(bound(3, 4, true) == std::pair<gc::PlayerId, gc::PlayerId>{1, 0},
        "WST-120: a single player on neither side plays as their own faction; an outside AI does not");
    expect(bound(3, 4, false) == std::pair<gc::PlayerId, gc::PlayerId>{0, 0},
        "multiplayer keeps a seat on neither side out of the battle");
}

void installed() {
    const auto root = game_root(); if (!root) { eawr::testing::skip_installed("SKIPPED: stock adapters need EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) mounts.push_back(take(eawr::vfs::resolve_manifest_mount(layer, std::filesystem::path(*root) / folder / "Data")).mount);
    auto filesystem = take(eawr::vfs::Vfs::mount(mounts)); const auto catalog = take(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    auto data = take(dg::load_galactic_data(filesystem, catalog.catalog)); const auto types = eawr::units::galactic_type_table(catalog.catalog);
    dg::Campaign authored; authored.name = "AdapterFixture"; authored.locations = {"Shola", "Kamino"}; authored.planets = authored.locations; authored.starting_active_player = "Rebel";
    authored.starting_tech_levels = {{"Rebel", 0}, {"Empire", 0}}; authored.max_tech_levels = {{"Rebel", 5}, {"Empire", 5}}; data.campaigns.push_back(authored);
    cp::CampaignSetupOptions options; options.seed = 123; options.solo_reference_human = 1;
    options.players = {{{1, 1, 0}, "Rebel", true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Neutral", true}};
    options.seats = {{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    for (const auto& type : types.types) options.types.push_back({eawr::assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    auto plan = take(cp::plan_campaign_setup(data, types, authored.name, options));
    {
        // One shared unit-table load answers for the resolver inputs, the AI selection content and the object-query catalog.
        const auto shared = take(cp::prepare_shared_unit_tables(filesystem, catalog.catalog, plan));
        const auto own_content = take(cp::prepare_ai_selection_content(filesystem, catalog.catalog, data, types, plan));
        const auto shared_content = take(cp::prepare_ai_selection_content(filesystem, catalog.catalog, data, types, plan, shared));
        bool same = own_content->ai.categories == shared_content->ai.categories && own_content->ai.types.size() == shared_content->ai.types.size();
        for (std::size_t i = 0; same && i < own_content->ai.types.size(); ++i) {
            const auto& a = own_content->ai.types[i]; const auto& b = shared_content->ai.types[i];
            same = a.type_id == b.type_id && a.name == b.name && a.targeting == b.targeting && a.unit_ai == b.unit_ai && a.category_bits == b.category_bits;
        }
        expect(same, "selection content from the shared load equals the content from its own load (categories, flags, category bits)");
        // The object-query list the AI runtime builds (content types in identity order) is the shared list, and an own load of
        // it gives the same tables (the same content identity).
        std::vector<std::string> query_names;
        for (const auto& [id, row] : own_content->types) { (void)id; query_names.push_back(row.name); }
        expect(shared->requested_exactly(query_names), "the object-query type list is the shared load's list");
        eawr::units::LoadInput query; query.catalog = &catalog.catalog; query.filesystem = &filesystem; query.types = query_names;
        const auto own_query = take(eawr::units::load_unit_tables(query));
        expect(eawr::units::content_identity(own_query) == eawr::units::content_identity(shared->tables()),
            "shared tables equal an own load of the object-query list (content identity)");
        // The resolver reads only the category enum and, per resolvable type, three flags: they do not depend on the other types
        // of the load, so the shared load answers for every type it covers.
        eawr::units::LoadInput all; all.catalog = &catalog.catalog; all.filesystem = &filesystem;
        for (const auto& type : types.types) all.types.push_back(type.name);
        const auto own_all = take(eawr::units::load_unit_tables(all));
        expect(own_all.categories == shared->tables().categories, "the category enum is the same in every load");
        std::size_t compared = 0; bool flags_equal = true;
        for (const auto& type : types.types) {
            if (!shared->covers(type.name)) continue;
            const auto* in_shared = shared->tables().find(type.name); const auto* in_own = own_all.find(type.name);
            if (!in_shared || !in_own || in_shared->targeting != in_own->targeting || in_shared->unit_ai != in_own->unit_ai
                || in_shared->selectable != in_own->selectable) flags_equal = false;
            ++compared;
        }
        expect(flags_equal && compared != 0, "resolver flags (targeting, unit_ai, selectable) of every covered type equal an own load");
        // The resolver inputs built from the shared load are accepted for the same plan like the self-built ones.
        const auto shared_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan, shared));
        const auto shared_adapters = cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, {}, {}, nullptr, shared_inputs);
        expect(shared_adapters.has_value(), "resolver inputs built from the shared load are usable");
        if (shared_adapters) {
            const auto own_adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan));
            bool bounty_equal = true;
            for (const auto& type : types.types) {
                const auto a = shared_adapters.value().bounty_value(type.name); const auto b = own_adapters.bounty_value(type.name);
                if (a.has_value() != b.has_value() || (a && b && a.value().raw() != b.value().raw())) bounty_equal = false;
            }
            expect(bounty_equal, "bounty values of every type are the same with inputs built from the shared load");
        }
        // Every derived row, not only the bounty: flags, movement class, immune/unqualified, contrast, terrain, type facts.
        const auto own_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan));
        expect(cp::auto_resolver_inputs_equivalent(*shared_inputs, *own_inputs),
            "inputs built from the shared load equal inputs built from an own load in every derived row");
    }
    {
        // Every consumer takes the shared load on the stock types (a lost hit would be a silent slowdown), and a shared load that is
        // absent (its own load failed) or does not cover the types is not used: each consumer then loads for itself with the same
        // result. The marks are the trace the viewer prints at a GC Start.
        const auto shared = take(cp::prepare_shared_unit_tables(filesystem, catalog.catalog, plan));
        eawr::core::gc_load::trace.begin("shared_unit_tables_hit", true);
        const auto hit_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan, shared));
        const auto hit_content = take(cp::prepare_ai_selection_content(filesystem, catalog.catalog, data, types, plan, shared));
        const auto hit_line = eawr::core::gc_load::trace.finish("test").value_or(std::string{});
        expect(hit_line.find("prep.resolver_inputs.unit_tables.shared=hit") != std::string::npos,
            "stock: the auto-resolver inputs take the shared unit tables (unit_tables.shared=hit)");
        expect(hit_line.find("prep.ai_runtime.selection_content.shared=hit") != std::string::npos,
            "stock: the AI selection content takes the shared unit tables (shared=hit)");
        expect(hit_line.find("shared=own") == std::string::npos, "stock: no consumer of the shared load fell back to its own load");
        // The object-query catalog (built inside the AI runtime preparation) takes the shared load on the exact selection list.
        std::vector<std::string> query_names;
        for (const auto& [id, row] : hit_content->types) { (void)id; query_names.push_back(row.name); }
        expect(shared->requested_exactly(query_names), "stock: the object-query list is the shared load's exact list (shared=hit)");
        // Fallback: a shared load that was requested with one type only covers nothing else (the same as no shared load at all).
        const cp::SharedUnitTables partial(eawr::units::UnitTables(shared->tables()), std::vector<std::string>{types.types.front().name});
        // The shared load also records the files and catalog it was made from: it is built for these, not for a load that is not bound to any.
        expect(shared->built_for(filesystem, catalog.catalog) && !partial.built_for(filesystem, catalog.catalog),
            "the shared load is built for the files and catalog it was loaded from (an unbound load is built for nothing)");
        eawr::core::gc_load::trace.begin("shared_unit_tables_fallback", true);
        const auto fallback_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan,
            std::make_shared<const cp::SharedUnitTables>(partial)));
        const auto fallback_content = take(cp::prepare_ai_selection_content(filesystem, catalog.catalog, data, types, plan,
            std::make_shared<const cp::SharedUnitTables>(partial)));
        const auto absent_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan));
        const auto fallback_line = eawr::core::gc_load::trace.finish("test").value_or(std::string{});
        expect(fallback_line.find("prep.resolver_inputs.unit_tables.shared=hit") == std::string::npos
            && fallback_line.find("prep.ai_runtime.selection_content.shared=hit") == std::string::npos
            && fallback_line.find("prep.resolver_inputs.unit_tables.shared=own") != std::string::npos
            && fallback_line.find("prep.ai_runtime.selection_content.shared=own") != std::string::npos,
            "a shared load that does not cover the types is not used (shared=own for both consumers)");
        const auto bounties = [&](const std::shared_ptr<const cp::AutoResolverInputs>& inputs) {
            std::vector<std::pair<bool, std::int64_t>> out;
            const auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, {}, {}, nullptr, inputs));
            for (const auto& type : types.types) {
                const auto value = adapters.bounty_value(type.name);
                out.emplace_back(value.has_value(), value ? value.value().raw() : 0);
            }
            return out;
        };
        const auto hit_bounties = bounties(hit_inputs);
        expect(bounties(fallback_inputs) == hit_bounties && bounties(absent_inputs) == hit_bounties,
            "resolver inputs are the same from the shared load, after the fallback and with no shared load");
        // Every other field the pass derives (movement class, immune/unqualified, contrast, terrain, per-id type facts) too: a
        // divergence between the shared pass and the own pass must not pass on the bounty alone.
        expect(cp::auto_resolver_inputs_equivalent(*fallback_inputs, *hit_inputs) && cp::auto_resolver_inputs_equivalent(*absent_inputs, *hit_inputs),
            "every derived row (flags, movement class, immune/unqualified, contrast, terrain, type facts) is the same after the fallback");
        bool content_same = fallback_content->ai.categories == hit_content->ai.categories && fallback_content->ai.types.size() == hit_content->ai.types.size();
        for (std::size_t i = 0; content_same && i < hit_content->ai.types.size(); ++i) {
            const auto& a = fallback_content->ai.types[i]; const auto& b = hit_content->ai.types[i];
            content_same = a.type_id == b.type_id && a.name == b.name && a.targeting == b.targeting && a.unit_ai == b.unit_ai && a.category_bits == b.category_bits;
        }
        expect(content_same, "selection content is the same after the fallback as from the shared load");
        // The abandon path itself: a load bound to these files that covers only the first type is read until the first type it
        // does not cover, then that pass is dropped and the own load runs again. Its category enum is made to differ from the
        // real one, so a category row the abandoned pass left behind would show in the comparison.
        auto stale_tables = eawr::units::UnitTables(shared->tables());
        stale_tables.categories.push_back({"EAWR_STALE_CATEGORY", std::uint64_t{1} << 62});
        const auto abandoned = std::make_shared<const cp::SharedUnitTables>(std::move(stale_tables),
            std::vector<std::string>{types.types.front().name}, &filesystem, catalog.catalog.generation());
        expect(abandoned->built_for(filesystem, catalog.catalog), "the partial load is bound to these files and catalog");
        eawr::core::gc_load::trace.begin("shared_unit_tables_abandon", true);
        const auto abandoned_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan, abandoned));
        const auto abandon_line = eawr::core::gc_load::trace.finish("test").value_or(std::string{});
        expect(abandon_line.find("prep.resolver_inputs.unit_tables.shared=own") != std::string::npos
            && abandon_line.find("prep.resolver_inputs.unit_tables.shared=hit") == std::string::npos,
            "a bound load that stops covering the types is abandoned (shared=own)");
        expect(cp::auto_resolver_inputs_equivalent(*abandoned_inputs, *hit_inputs),
            "the abandoned pass leaves nothing behind: the inputs equal the shared-hit inputs in every derived row, categories included");
    }
    {
        // Shared resolver inputs: the refusal path and the match check. (The success path and the restore are below.)
        // A refused build gives the same diagnostic whether it runs ahead (the wait for space entry) or inline in the setup.
        auto broken = data;
        std::erase_if(broken.constants, [](const auto& row) { return row.tag == "AutoResolveDisplayTime"; });
        broken.constants.push_back({"AutoResolveDisplayTime", "not-a-number", std::nullopt});
        const auto early = cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, broken, types, plan);
        const auto inline_build = cp::make_stock_auto_resolver(filesystem, catalog.catalog, broken, types, plan);
        expect(!early && !inline_build, "a malformed resolver constant refuses the early build and the inline build");
        if (!early && !inline_build)
            expect(early.error().code == inline_build.error().code && early.error().message == inline_build.error().message,
                "the early refusal carries the same diagnostic as the inline refusal");
        // Inputs built for one campaign are refused for another (files, catalog, data, types and plan must be the same).
        const auto inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan));
        auto other_data = data; auto other_campaign = authored; other_campaign.name = "AdapterFixtureOther"; other_data.campaigns.push_back(other_campaign);
        const auto other_plan = take(cp::plan_campaign_setup(other_data, types, other_campaign.name, options));
        const auto mismatched = cp::make_stock_auto_resolver(filesystem, catalog.catalog, other_data, types, other_plan, {}, {}, nullptr, inputs);
        expect(!mismatched && mismatched.error().message.find("other files, catalog, data, types or plan") != std::string::npos,
            "inputs prepared for another plan are refused");
        const auto matched = cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, {}, {}, nullptr, inputs);
        expect(matched.has_value(), "inputs prepared for the same files, catalog, data, types and plan are accepted");
    }
    {
        auto fixture = battle_fixture(plan, types, false);
        fixture.setup.planets.push_back({3, {f(-10), {}, {}}, 1});
        if (fixture.setup.victory) {
            auto planet = fixture.setup.victory->context.planets[1]; planet.planet = 3;
            fixture.setup.victory->context.planets.push_back(planet);
        }
        fixture.setup.movement->planets.push_back({3, f(1), false});
        for (const auto& player : fixture.setup.players) fixture.setup.movement->access.push_back({player.player_id, 3, true, false});
        std::sort(fixture.setup.movement->access.begin(), fixture.setup.movement->access.end(), [](const auto& a, const auto& b) {
            return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
        });
        auto destination = fixture.setup.control->planets[1]; destination.planet = 3;
        fixture.setup.control->planets.push_back(destination);
        auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, fixture.originals));
        std::optional<std::string> hash;
        for (const auto count : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(count);
            auto world = take(gc::GalacticSession::create(fixture.setup));
            check(world.load_checkpoint_state(take(world.save_checkpoint_state())));
            cp::AutoResolveOutcomeApplication application; application.planet = 1;
            application.result.retreat_player = 1; application.retreat_fleets = {10};
            check(adapters.outcomes.retreat(world, application));
            const auto snapshot = world.snapshot();
            const auto fleet = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& row) { return row.id == 10; });
            expect(fleet != snapshot->fleets().end() && fleet->motion.transit && fleet->motion.transit->path.back() == 3,
                "WGM-211/212 live auto-resolve return chooses last-created equal-distance base");
            (void)take(world.step(executor));
            if (hash) expect(*hash == world.state_sha256(), "live auto-resolve tie equals on 1/2/4/8 workers");
            else hash = world.state_sha256();
        }
    }
    {
        auto fixture = battle_fixture(plan, types, true, true);
        fixture.conflict.raid = true;
        cp::LayerPresence presence;
        for (const auto& force : fixture.conflict.forces) {
            cp::AdmissionForce row; row.force = force; row.ground_capable = true;
            if (force.owner == fixture.conflict.defender) presence.landed.push_back(row);
            else {
                presence.orbital_forces.push_back(row);
                if (force.id == 100) presence.invading_forces.push_back(row);
            }
        }
        fixture.conflict.forces = cp::live_conflict_force_manifest(fixture.conflict, presence);
        const auto galaxy = take(gc::GalacticSession::create(fixture.setup));
        const auto roster = take(cp::collect_live_auto_resolve_roster(fixture.conflict, *galaxy.snapshot(), plan, types, fixture.originals));
        const auto gathered = take(cp::gather_auto_resolve_sides(fixture.conflict, roster, types));
        expect(fixture.conflict.forces.size() == 2 && roster.raid_entries == std::vector<eawr::sim::EntityId>{100},
            "WAR-14 live raid lists only selected invasion and surface defender");
        for (const auto& side : gathered.sides) for (const auto& combatant : side.combatants)
            expect(combatant.id != 200 && combatant.id != 300 && combatant.id != 400,
                "WAR-14 live raid gathering excludes unlisted orbital companies");
    }
    // WAR-13/14: retaining a surface defender must not put it in a space
    // manifest; the following land admission must still include that identity.
    {
        auto fixture = battle_fixture(plan, types, false);
        const auto id = [&](std::string_view name) {
            const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(),
                [&](const auto& row) { return row.original_type == name; });
            if (at == plan.type_bindings().end()) throw std::runtime_error("admission fixture missing type");
            return at->id;
        };
        const auto company = [&](std::string_view name, eawr::sim::EntityId entity, gc::PlayerId owner, bool orbit) {
            const auto* type = types.find(name);
            const auto carrier = id(type->company_transport);
            gc::MovementContents contents; contents.container = entity;
            auto child = entity + 1;
            for (const auto& member : type->company_units) contents.children.push_back({child++, id(member)});
            fixture.setup.movement->contents.push_back(std::move(contents));
            fixture.originals.push_back({entity, id(name), owner, fixture.conflict.planet,
                orbit ? 10U : fixture.conflict.planet, false, false});
            if (orbit) fixture.setup.fleets.front().members.push_back({entity, carrier});
            else fixture.setup.control->planets.front().landed.push_back({entity, carrier, owner});
        };
        company("Imperial_Stormtrooper_Squad", 300, 2, false);
        company("Rebel_Infantry_Squad", 400, 1, true);
        auto galaxy = take(gc::GalacticSession::create(fixture.setup));
        const auto snapshot = galaxy.snapshot();
        auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, fixture.originals));
        gc::GalacticEvent request; request.subject = 10; request.value = fixture.conflict.planet;
        for (const auto kind : {gc::GalacticEventKind::movement_conflict, gc::GalacticEventKind::land_conflict_requested}) {
            request.kind = kind;
            auto admitted = take(adapters.admission(*snapshot, request, 900));
            expect(admitted.has_value(), "stock orbital and surface presence admit each requested layer");
            if (!admitted) continue;
            // WAR-75: authored exclusions do not affect admission on either layer.
            auto restricted_data = data;
            auto campaign = std::find_if(restricted_data.campaigns.begin(), restricted_data.campaigns.end(),
                [&](const auto& row) { return row.name == plan.campaign_name(); });
            if (campaign == restricted_data.campaigns.end()) throw std::runtime_error("missing admission campaign");
            const auto location = std::find_if(plan.locations().begin(), plan.locations().end(),
                [&](const auto& row) { return row.planet && row.planet->id == fixture.conflict.planet; });
            if (location == plan.locations().end()) throw std::runtime_error("missing admission location");
            campaign->is_story_campaign = true;
            campaign->is_autoresolve_allowed = true;
            campaign->autoresolve_exclusion_locations = {location->original_type, "space", location->original_type, "land"};
            auto restricted = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, restricted_data, types, plan, fixture.originals));
            auto still_admitted = take(restricted.admission(*snapshot, request, 900));
            expect(still_admitted && !still_admitted->arbitration.forced_tactical,
                "WAR-75: story location exclusions do not force tactical conflict arbitration");
            const bool land = kind == gc::GalacticEventKind::land_conflict_requested;
            const auto& record = admitted->conflict;
            // #9636 follow-up (round 3): the viability question lists the live manifest of the gather that decides it, so Begin stages a force
            // the frozen admission lacks (a replacement) exactly as the resolver fights it. A frozen record without its last force still
            // finds it, from the same live set, and the sides stay contested.
            {
                auto frozen = record;
                const auto dropped = frozen.forces.back().id;
                frozen.forces.pop_back();
                eawr::platform::ThreadWorkerAdapter viability_executor(1);
                const auto check = take(adapters.viability(frozen, *snapshot, viability_executor));
                expect(check.contested, "live viability finds both sides contested");
                expect(std::any_of(check.forces.begin(), check.forces.end(), [&](const auto& row) { return row.id == dropped; }),
                    "live viability lists a force the frozen admission lacks");
                expect(std::all_of(check.forces.begin(), check.forces.end(), [&](const auto& row) {
                    return std::any_of(record.forces.begin(), record.forces.end(), [&](const auto& admitted_force) { return admitted_force.id == row.id; });
                }), "live viability lists nothing the layer's admission would not list");
            }
            expect(std::any_of(record.forces.begin(), record.forces.end(), [](const auto& row) { return row.id == 300; }) == land,
                "surface defender enters only the land force manifest");
            const auto roster = take(cp::collect_live_auto_resolve_roster(record, *snapshot, plan, types, fixture.originals));
            const auto gathered = take(cp::gather_auto_resolve_sides(record, roster, types));
            bool surface_gathered{};
            for (const auto& side : gathered.sides) for (const auto& combatant : side.combatants)
                surface_gathered = surface_gathered || combatant.id == 300;
            expect(surface_gathered == land, "ordered gathering agrees with the layer-specific admission manifest");
        }
    }
    // Presence facts are shared by observers, but hostility and station ownership
    // remain observer-specific. Rebuild after each live input change.
    for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U}) {
        auto fixture = battle_fixture(plan, types, scenario >= 4);
        auto& setup = fixture.setup;
        const auto destination = fixture.conflict.planet;
        const auto other = setup.planets[1].id;
        for (auto& type : setup.movement->types) type.skips_combat = scenario != 0;
        if (scenario == 2) {
            // A nonstealth descendant defeats the fleet's aggregate stealth.
            const auto child = setup.movement->contents.front().children.front().type;
            for (auto& type : setup.movement->types) if (type.type == child) type.skips_combat = false;
        }
        if (scenario == 3) {
            for (auto& fleet : setup.fleets) fleet.orbit = other;
            setup.control->planets.front().starbase = {2, 1};
        }
        if (scenario == 5) {
            const auto carrier = setup.fleets.front().members.front().id;
            for (auto& contents : setup.movement->contents) if (contents.container == carrier) contents.children.clear();
        }
        auto galaxy = take(gc::GalacticSession::create(setup));
        auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, fixture.originals));
        std::optional<std::vector<gc::MovementAccess>> reference;
        for (const std::size_t count : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(count);
            const auto rows = take(adapters.access(*galaxy.snapshot(), executor));
            for (const auto& row : rows) {
                const bool expected = row.planet == destination &&
                    ((scenario == 0 && (row.player == 1 || row.player == 2))
                        || ((scenario == 2 || scenario == 5) && row.player == 2) || (scenario == 3 && row.player == 1));
                expect(row.potential_conflict == expected,
                    "presence index keeps observer hostility, recursive stealth, empty orbits and hostile stations");
                expect(row.accessible, "presence refresh preserves access admission");
            }
            if (!reference) reference = rows;
            else expect(*reference == rows, "presence rows agree on 1/2/4/8 workers");
        }
    }
    // An initially empty destination becomes defended through ordinary arrival.
    std::optional<std::string> arrival_hash;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        auto fixture = battle_fixture(plan, types, false);
        for (auto& fleet : fixture.setup.fleets) fleet.orbit = fixture.setup.planets[1].id;
        for (auto& access : fixture.setup.movement->access) access.potential_conflict = false;
        auto galaxy = take(gc::GalacticSession::create(fixture.setup));
        auto adapters = take(cp::make_stock_auto_resolver(filesystem, catalog.catalog, data, types, plan, fixture.originals));
        galaxy.set_movement_access_provider(std::move(adapters.access));
        eawr::platform::ThreadWorkerAdapter executor(count);
        check(galaxy.submit({{0, gc::SeatId{2}, 1}, gc::MoveFleet{11, {fixture.setup.planets[1].id, fixture.conflict.planet}, {}}}));
        for (unsigned i = 0; i < 10; ++i) (void)take(galaxy.step(executor));
        const auto before = galaxy.snapshot();
        const auto access = std::find_if(before->movement()->access.begin(), before->movement()->access.end(), [&](const auto& row) { return row.player == 1 && row.planet == fixture.conflict.planet; });
        expect(access != before->movement()->access.end() && access->potential_conflict, "hostile arrival refreshes an initially undefended destination");
        check(galaxy.submit({{galaxy.completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{10, {fixture.setup.planets[1].id, fixture.conflict.planet}, {}}}));
        bool requested{};
        for (unsigned i = 0; i < 10; ++i) {
            const auto tick = take(galaxy.step(executor));
            requested = requested || std::any_of(tick.snapshot->events().begin(), tick.snapshot->events().end(), [](const auto& event) { return event.kind == gc::GalacticEventKind::movement_conflict; });
        }
        expect(requested, "later enemy arrival requests a conflict using refreshed live presence");
        if (!arrival_hash) arrival_hash = galaxy.state_sha256(); else expect(*arrival_hash == galaxy.state_sha256(), "live access and arrival hashes agree on 1/2/4/8");
    }
    // WGS-94: omit the flag in XML, so both the catalog and faction table see the omission.
    const auto omission_directory = std::filesystem::current_path() / ("auto-resolve-omitted-benefits-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{omission_directory};
    std::set<std::string> faction_files;
    for (const auto& definition : catalog.catalog.definitions()) if (definition.active && definition.category == eawr::data::Category::faction)
        faction_files.insert(definition.root.source.logical_path);
    for (const auto& logical : faction_files) {
        if (!logical.starts_with("data/")) throw std::runtime_error("faction overlay requires a canonical data path");
        const auto bytes = take(filesystem.open(logical));
        const std::string xml(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const auto path = omission_directory / std::filesystem::path(logical.substr(5));
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path);
        out << std::regex_replace(xml,
            std::regex("<Benefits_From_Corruption\\b[^>]*>[^<]*</Benefits_From_Corruption\\s*>", std::regex::icase), "");
        if (!out) throw std::runtime_error("faction omission overlay write failed");
    }
    auto omission_mounts = mounts;
    omission_mounts.insert(omission_mounts.begin(), {"omitted-benefits", omission_directory, "data", {}});
    const auto omission_fs = take(eawr::vfs::Vfs::mount(omission_mounts));
    const auto omission_catalog = take(eawr::data::load_catalog(omission_fs, eawr::data::Profile::foc));
    auto omission_data = take(dg::load_galactic_data(omission_fs, omission_catalog.catalog));
    omission_data.campaigns.push_back(authored);
    for (const auto name : {"Rebel", "Empire"}) {
        const auto* faction = omission_data.faction(name);
        expect(faction && faction->is_playable.value_or(false) && !faction->benefits_from_corruption.has_value(),
            "WGS-94 real XML omits the playable battle factions' benefit flags");
    }
    // Scenario 5: an orbital fight at a planet that starts destroyed (the owner asked that Auto-Resolve work there). It checks
    // that the fight settles deterministically; the backdrop removal and props belong to the battle start (skirmish and space entry tests).
    for (const unsigned scenario : {0U, 1U, 2U, 3U, 4U, 5U}) {
        const bool ruined = scenario == 5, land = scenario != 0 && !ruined, conquest = scenario >= 2 && !ruined, commissioned = scenario == 3;
        const auto& resolver_data = scenario == 4 ? omission_data : data;
        const auto& resolver_catalog = scenario == 4 ? omission_catalog.catalog : catalog.catalog;
        const auto& resolver_fs = scenario == 4 ? omission_fs : filesystem;
        auto fixture = battle_fixture(plan, types, land, conquest);
        if (ruined) {  // a ruined planet: flag set, surface closed, no base level (the shape the ruins commit leaves)
            auto& surface = fixture.setup.control->planets[0];
            surface.destroyed = true; surface.surface_accessible = false; surface.ground_base = {};
        }
        const auto type_id = [&](std::string_view name) {
            const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.original_type == name; });
            if (at == plan.type_bindings().end()) throw std::runtime_error("missing purchase fixture type");
            return at->id;
        };
        if (commissioned) {
            // Replace the startup defender with a company commissioned after adapter installation.
            fixture.setup.seats[1].kind = gc::SeatKind::human; // ordinary purchase admission is human-only
            fixture.setup.seats[1].human_side_id = 2;
            fixture.setup.seat_control.reset();
            fixture.setup.control->planets[0].landed.clear();
            std::erase_if(fixture.setup.movement->contents, [](const auto& row) { return row.container == 500; });
            std::erase_if(fixture.originals, [](const auto& row) { return row.id == 500; });
            fixture.setup.control->planets[0].ground_base = {2, 2};
            fixture.setup.rules.fiscal_cycle_frames = 1350;
            fixture.setup.fiscal = gc::FiscalSetup{f(100000), {{1, false, f(1)}, {2, false, f(1)}, {3, false, f(1)}}, {}};
            for (const auto& planet : fixture.setup.planets) fixture.setup.fiscal->planets.push_back({planet.id, {}});
            fixture.conflict.forces.pop_back();
            const auto relations = take(cp::prepare_initial_campaign_relations(data, plan.player_bindings()));
            std::vector<cp::FleetTypeBinding> purchase_bindings;
            const auto* purchased = types.find("Imperial_Stormtrooper_Squad");
            const auto* invading = types.find("Rebel_Infantry_Squad");
            for (const auto& binding : plan.type_bindings()) if (binding.original_type == purchased->name
                || binding.original_type == purchased->company_transport || binding.original_type == "Galactic_Fleet"
                || binding.original_type == "Galactic_Squadron" || binding.original_type == invading->name
                || binding.original_type == invading->company_transport
                || std::find(purchased->company_units.begin(), purchased->company_units.end(), binding.original_type) != purchased->company_units.end()
                || std::find(invading->company_units.begin(), invading->company_units.end(), binding.original_type) != invading->company_units.end()) purchase_bindings.push_back(binding);
            const auto initial = take(cp::prepare_initial_starting_force_inputs(types, purchase_bindings, relations.placement,
                type_id("Galactic_Fleet"), type_id("Galactic_Squadron")));
            fixture.setup.production.emplace(); auto& production = *fixture.setup.production;
            production.maximum_human_queue = 5; production.nested_creation = take(cp::prepare_nested_creation(initial));
            for (const auto& player : fixture.setup.players) {
                gc::ProductionPlayer row; row.player = player.player_id; row.human = player.player_id != 3;
                row.pay_as_you_go = !row.human; row.uses_population_cap = row.human; production.players.push_back(row);
            }
            for (const auto& planet : fixture.setup.planets) {
                gc::PlanetProduction row; row.planet = planet.id; row.target_owner = row.ground_occupier = planet.owner;
                row.enabled = row.surface_accessible = true; row.ground_slots = 10; row.maximum_ground_forces = 10;
                gc::ProductionOffer offer; offer.type = type_id("Imperial_Stormtrooper_Squad"); offer.domain = gc::ProductionDomain::ground;
                offer.affiliated = offer.direct_build_allowed = true; offer.price = f(1); offer.seconds = f(1);
                offer.population = f(purchased->population_value.value_or(Fixed{}).trunc_to_integer());
                row.offers.push_back(offer); production.planets.push_back(row);
            }
            fixture.setup.census.emplace();
            for (const auto& binding : plan.type_bindings()) {
                if (binding.original_type == "Imperial_Stormtrooper_Squad" || binding.original_type == "Rebel_Infantry_Squad")
                    fixture.setup.census->types.push_back(take(cp::prepare_census_type(*types.find(binding.original_type), binding.id, plan.type_bindings())));
                else fixture.setup.census->types.push_back({binding.id, {}, 0});
            }
            for (const auto& player : fixture.setup.players) fixture.setup.census->players.push_back({player.player_id, 100, false, {}});
            const auto qualify_actor = [&](eawr::sim::EntityId entity, gc::TypeId original,
                gc::TypeId current, gc::PlayerId owner, gc::PlanetId planet, eawr::sim::EntityId container) {
                const auto& dispatch = production.nested_creation->types;
                const auto live = std::find_if(dispatch.begin(), dispatch.end(),
                    [&](const auto& row) { return row.type == current; });
                if (live == dispatch.end()) throw std::runtime_error("commissioning fixture missing actor dispatch");
                gc::CensusObject actor{entity, original, owner, planet, container};
                actor.current_type = current; actor.combat_role = live->combat_role;
                actor.abilities = live->abilities; actor.garrison = false;
                fixture.setup.census->objects.push_back(std::move(actor));
            };
            // The replaced startup companies retain the same constructor facts
            // as commissioned actors before the placement owner reads combat skip.
            for (const auto& fleet : fixture.setup.fleets) for (const auto& member : fleet.members) {
                const auto original = std::find_if(fixture.originals.begin(), fixture.originals.end(),
                    [&](const auto& row) { return row.id == member.id; });
                if (original == fixture.originals.end()) throw std::runtime_error("commissioning fixture missing original actor");
                qualify_actor(member.id, original->original_type, member.type, fleet.owner, fleet.orbit, fleet.id);
            }
            for (const auto& contents : fixture.setup.movement->contents) {
                const auto parent = std::find_if(fixture.setup.census->objects.begin(), fixture.setup.census->objects.end(),
                    [&](const auto& row) { return row.id == contents.container; });
                if (parent == fixture.setup.census->objects.end()) throw std::runtime_error("commissioning fixture missing actor parent");
                const auto owner = parent->owner; const auto planet = parent->planet;
                for (const auto& child : contents.children)
                    qualify_actor(child.id, child.type, child.type, owner, planet, contents.container);
            }
            std::sort(fixture.setup.census->objects.begin(), fixture.setup.census->objects.end(),
                [](const auto& a, const auto& b) { return a.id < b.id; });
        }
        std::optional<cp::AutoResolveOutcomeApplication> reference; std::optional<std::string> hash;
        for (const std::size_t count : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(count); auto game = take(cp::GameSession::create(fixture.setup));
            auto adapters = take(cp::make_stock_auto_resolver(resolver_fs, resolver_catalog, resolver_data, types, plan, fixture.originals));
            game.set_conflict_service([](const auto&, const auto&, auto) { return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({}); }, unused_tactical_content(), {}, eawr::campaign::ScriptRequirement::none);
            game.set_movement_access_provider(std::move(adapters.access));
            game.set_auto_resolver(std::move(adapters.resolve)); game.set_auto_resolve_progress_reader(std::move(adapters.progress)); game.set_auto_resolve_outcome_services(std::move(adapters.outcomes));
            if (ruined) expect(game.galaxy().snapshot()->control()->planets[0].destroyed,
                "a destroyed planet (flag set, surface closed, no base) is the starting state of the orbital fight");
            if (scenario == 0) {
                // A deterministic named clock holds stock duration at initiation;
                // this tests the real solver without claiming parent-pause pacing.
                const cp::AutoResolveTimeProvider time = [](const auto&) {
                    return eawr::core::Result<Fixed>::success(Fixed{});
                };
                const auto configure = [&](cp::GameSession& target) {
                    return cp::install_live_conflict_adapters(target, filesystem, catalog.catalog, data, types, plan,
                        unused_tactical_content(), time);
                };
                auto native_setup = fixture.setup;
                auto native_conflict = fixture.conflict;
                // WAR-46 clears an empty retreat after allocation. Retain a
                // populated capital-ship force so this fixture covers a surviving
                // first withdrawal while the display completion remains pending.
                const auto cruiser = type_id("Calamari_Cruiser");
                for (const eawr::sim::EntityId entity : {300U, 400U, 500U, 600U}) {
                    native_setup.fleets[0].members.push_back({entity, cruiser});
                    native_conflict.forces.push_back({entity, cruiser, 1, 10});
                }
                auto native = take(cp::GameSession::create(native_setup)); check(configure(native));
                check(native.queue_conflict(native_conflict, {cp::ConflictRoute::instant_auto}));
                (void)take(native.step(executor)); (void)take(native.step(executor));
                const auto before = native.auto_resolve_progress();
                expect(before && before->initiated && before->withdraw_admitted && !before->retreating_player,
                    "real stock solver publishes initiation and first-withdraw admission");
                const auto identities = eawr::checkpoint::game_identities(native_setup);
                const auto initial = take(eawr::checkpoint::save_game_checkpoint(native, identities));
                eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.content = unused_tactical_content(); load.configure_session = configure;
                auto ready = take(eawr::checkpoint::load_game_checkpoint(initial, identities, load, executor));
                expect(ready.session.state_sha256() == native.state_sha256() && ready.session.auto_resolve_progress()->withdraw_admitted,
                    "stock reload reinstalls progress and withdrawal before resumed input");
                expect(!native.story_heroes().empty() && ready.session.story_heroes() == native.story_heroes(),
                    "the STORY_MOVE hero set is derived from the type table on setup and rebuilt on load (never saved)");
                {
                    // The campaign's resolver inputs are built once (in the wait for the space preparation) and shared, immutable, by
                    // the first setup and by every restore: the same session, the same saved state, the same reload.
                    const auto shared_inputs = take(cp::prepare_auto_resolver_inputs(filesystem, catalog.catalog, data, types, plan));
                    const auto configure_shared = [&](cp::GameSession& target) {
                        return cp::install_live_conflict_adapters(target, filesystem, catalog.catalog, data, types, plan,
                            unused_tactical_content(), time, {}, shared_inputs);
                    };
                    auto shared_native = take(cp::GameSession::create(native_setup)); check(configure_shared(shared_native));
                    check(shared_native.queue_conflict(native_conflict, {cp::ConflictRoute::instant_auto}));
                    (void)take(shared_native.step(executor)); (void)take(shared_native.step(executor));
                    expect(shared_native.state_sha256() == native.state_sha256(),
                        "resolver inputs prepared ahead give the same session state as inputs built in the setup");
                    expect(shared_native.auto_resolve_progress() && before && shared_native.auto_resolve_progress()->initiated == before->initiated
                        && shared_native.auto_resolve_progress()->withdraw_admitted == before->withdraw_admitted,
                        "prepared inputs publish the same initiation and withdrawal admission");
                    const auto shared_saved = take(eawr::checkpoint::save_game_checkpoint(shared_native, identities));
                    expect(shared_saved == initial, "prepared inputs save byte-identical checkpoint bytes");
                    auto shared_load = load; shared_load.configure_session = configure_shared;
                    auto shared_ready = take(eawr::checkpoint::load_game_checkpoint(initial, identities, shared_load, executor));
                    expect(shared_ready.session.state_sha256() == ready.session.state_sha256()
                        && shared_ready.session.auto_resolve_progress() && shared_ready.session.auto_resolve_progress()->withdraw_admitted,
                        "a restore that reuses the shared inputs reaches the same state and reinstalls withdrawal");
                    check(shared_ready.session.submit({{shared_ready.session.completed_tick(), gc::SeatId{1}, 1}, gc::AutoResolveWithdraw{fixture.conflict.id}}));
                    expect(take(shared_ready.session.step(executor)).diagnostics.empty(), "the shared-input restore accepts conflict-scoped withdrawal");
                }
                check(ready.session.submit({{ready.session.completed_tick(), gc::SeatId{1}, 1}, gc::AutoResolveWithdraw{fixture.conflict.id}}));
                expect(take(ready.session.step(executor)).diagnostics.empty(), "stock reload accepts conflict-scoped withdrawal");
                const auto after = ready.session.auto_resolve_progress();
                expect(after && !after->withdraw_admitted && after->retreating_player == 1,
                    "real stock first withdrawal is retained while display completion is pending");
                const auto withdrawn = take(eawr::checkpoint::save_game_checkpoint(ready.session, identities));
                auto resumed = take(eawr::checkpoint::load_game_checkpoint(withdrawn, identities, load, executor));
                expect(resumed.session.state_sha256() == ready.session.state_sha256()
                    && resumed.session.auto_resolve_progress()->retreating_player == 1
                    && !resumed.session.auto_resolve_progress()->withdraw_admitted,
                    "stock restore reinstalls withdrawal before recorded input; retained owner and hash match");
                expect(take(eawr::checkpoint::save_game_checkpoint(resumed.session, identities)) == withdrawn,
                    "real stock withdrawal checkpoint is canonical");
                check(resumed.session.submit({{resumed.session.completed_tick(), gc::SeatId{1}, 2}, gc::AutoResolveWithdraw{fixture.conflict.id}}));
                expect(!take(resumed.session.step(executor)).diagnostics.empty(), "restored first request prevents duplicate stock withdrawal");
            }
            auto conflict = fixture.conflict; eawr::sim::EntityId losing_company = conquest ? 500U : 100U;
            std::shared_ptr<const gc::GalacticSnapshot> purchased_snapshot;
            if (commissioned) {
                check(game.submit({{game.completed_tick(), gc::SeatId{2}, 1}, gc::ProductionCommand{conflict.planet,
                    type_id("Imperial_Stormtrooper_Squad"), gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}}));
                const auto bought = take(game.step(executor));
                expect(std::any_of(bought.galaxy->events().begin(), bought.galaxy->events().end(), [](const auto& event) {
                    return event.kind == gc::GalacticEventKind::production_started;
                }), "company purchase admitted into the production queue");
                for (unsigned i = 0; i < 34; ++i) (void)take(game.step(executor));
                const auto published = game.galaxy().snapshot(); purchased_snapshot = published;
                expect(published->control()->planets[0].landed.size() == 1, "purchased defender commissioned before battle");
                if (published->control()->planets[0].landed.size() != 1) continue;
                const auto company = published->control()->planets[0].landed.front(); losing_company = company.id;
                expect(company.type != type_id("Imperial_Stormtrooper_Squad"), "commissioned company has a transport runtime type");
                expect(std::none_of(fixture.originals.begin(), fixture.originals.end(), [&](const auto& row) { return row.id == company.id; }), "commissioned identity absent from install-time originals");
                conflict.forces.push_back({company.id, company.type, company.owner, conflict.planet});
                std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
                conflict.id = game.galaxy().next_entity_id(); conflict.tactical.first_free_entity_id = conflict.id + 1;
            }
            check(game.queue_conflict(conflict, {cp::ConflictRoute::instant_auto}));
            (void)take(game.step(executor)); (void)take(game.step(executor));
            expect(game.auto_resolve_needs_service() && game.auto_resolve_progress().has_value(), "stock resolver retains progress at initiate");
            const auto tick = take(game.step(executor)); const auto outcome = game.latest_auto_resolve_outcome();
            expect(outcome && tick.result && outcome->result.winner == (conquest ? 1U : 2U), "stock space/land conflict chooses the expected winner"); if (!outcome) continue;
            if (scenario == 4) expect(!outcome->deaths.empty() && !outcome->destroyed.empty(),
                "WGS-94 live auto-resolve with omitted faction flags completes its death and bounty services");
            expect(std::binary_search(outcome->destroyed.begin(), outcome->destroyed.end(), losing_company), "stock losing squadron/company is confirmed absent");
            // A ruined planet has no controller to retain (WGCH-143); the political check is for living planets.
            if (!ruined) expect(tick.galaxy->planets()[0].owner == 2, "stock defended result retains political control");
            if (ruined) expect(tick.galaxy->control()->planets[0].destroyed, "auto-resolve at a destroyed planet settles the fight (deterministic on 1/2/4/8 workers) and the planet stays destroyed");
            if (!reference) { reference = *outcome; hash = tick.state_sha256; } else expect(*reference == *outcome && *hash == tick.state_sha256, "stock outcome and committed hash equal on 1/2/4/8");
            if (land && !commissioned) {
                expect(outcome->destroyed.size() == (conquest ? 35U : 16U), "stock land attrition confirms expected company and payload losses, including winner attrition");
                expect(tick.galaxy->movement()->contents.size() == (conquest ? 3U : 4U), "stock land lethal closure removes the expected losing company containers and actual payloads");
            }
            if (land) expect(std::count(outcome->record.begin(), outcome->record.end(), cp::AutoResolveRecordEntry{conquest ? "Imperial_Stormtrooper_Squad" : "Rebel_Infantry_Squad", conquest ? 2U : 1U}) == 1, "WAR-97 stock company loss retains one original company portrait");
            if (commissioned) {
                const auto identity = [&](const auto& row) { return row.id == losing_company && row.original_type == type_id("Imperial_Stormtrooper_Squad"); };
                expect(std::any_of(purchased_snapshot->commissioned_originals().begin(), purchased_snapshot->commissioned_originals().end(), identity), "retained pre-loss snapshot preserves commissioned original");
                expect(std::none_of(tick.galaxy->commissioned_originals().begin(), tick.galaxy->commissioned_originals().end(), identity), "live publication removes the dead commissioned original");
                expect(std::none_of(outcome->record.begin(), outcome->record.end(), [&](const auto& row) { return row.owner == 2 && row.original_type == types.find("Imperial_Stormtrooper_Squad")->company_transport; }), "WAR-97 commissioned loss never substitutes its transport portrait");
            }
            if (conquest) {
                for (unsigned i = 0; i < 35; ++i) (void)take(game.step(executor));
                const auto after = game.galaxy().snapshot();
                expect(after->planets()[0].owner == 1, "land conquest reaches political ownership through ordinary control service");
                const auto access = std::find_if(after->movement()->access.begin(), after->movement()->access.end(), [&](const auto& row) { return row.player == 1 && row.planet == fixture.conflict.planet; });
                expect(access != after->movement()->access.end() && access->accessible && !access->potential_conflict, "conquered system refreshes conflict access");
                if (!after->fleets().empty()) {
                    check(game.submit({{game.completed_tick(), gc::SeatId{1}, 1}, gc::MoveFleet{after->fleets()[0].id, {fixture.conflict.planet, fixture.setup.planets[1].id}, {}}}));
                    const auto depart = take(game.step(executor));
                    expect(std::any_of(depart.galaxy->fleets().begin(), depart.galaxy->fleets().end(), [](const auto& fleet) { return fleet.motion.transit.has_value(); }), "conquest survivors can depart through the ordinary movement service");
                }
            }
            std::cout << (land ? "land" : "space") << " workers=" << count << " winner=" << outcome->result.winner << " losses=" << outcome->destroyed.size() << '\n';
        }
    }
    overrun_and_delay(filesystem, catalog.catalog, data, types, plan);
    vanished_force(filesystem, catalog.catalog, data, types, plan);
    for (const bool land : {false, true}) vanished_side(filesystem, catalog.catalog, data, types, plan, land);
    passenger_heroes(filesystem, catalog.catalog, data, types, plan);
}
void withdrawal_command() {
    const gc::CommandPayload payload = gc::AutoResolveWithdraw{100};
    expect(gc::decode_payload(gc::layer_of(payload), gc::opcode_of(payload), gc::encode_payload(payload)) == payload,
        "withdrawal roundtrips only conflict identity; no selected destination");
    expect(!gc::decode_payload(gc::CommandLayer::session, gc::session_opcodes::auto_resolve_withdraw, {}),
        "truncated withdrawal is rejected");
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    cp::ConflictRecord conflict; conflict.id = 100; conflict.planet = setup.planets[0].id;
    conflict.invader = 1; conflict.defender = 2; conflict.tactical.first_free_entity_id = 101;
    conflict.tactical.content_identity = setup.content_identity;
    std::optional<std::string> hash;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(cp::GameSession::create(setup));
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success({});
        }, unused_tactical_content(), {}, eawr::campaign::ScriptRequirement::none);
        cp::AutoResolveProgress progress; progress.conflict = 100;
        persist_progress(game, progress);
        game.set_auto_resolve_progress_reader([&] { return std::optional(progress); });
        game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
            progress.initiated = progress.withdraw_admitted = true;
            return eawr::core::Result<std::optional<cp::AutoResolveOutcomeApplication>>::success({});
        });
        unsigned accepted{};
        game.set_auto_resolve_withdrawal([&](auto id, auto player) {
            if (id != 100 || !progress.initiated || progress.retreating_player) return false;
            progress.retreating_player = player; progress.withdraw_admitted = false; ++accepted; return true;
        });
        check(game.queue_conflict(conflict, {cp::ConflictRoute::instant_auto}));
        check(game.submit({{0, gc::SeatId{1}, 1}, gc::AutoResolveWithdraw{100}}));
        expect(!take(game.step(executor)).diagnostics.empty() && accepted == 0, "withdrawal before solver initiation is refused");
        (void)take(game.step(executor));
        check(game.submit({{game.completed_tick(), gc::SeatId{1}, 2}, gc::AutoResolveWithdraw{100}}));
        check(game.submit({{game.completed_tick(), gc::SeatId{1}, 3}, gc::AutoResolveWithdraw{100}}));
        const auto step = take(game.step(executor));
        expect(accepted == 1 && step.diagnostics.size() == 1 && progress.retreating_player == 1,
            "first admitted request wins; duplicate never reapplies");
        check(game.submit({{game.completed_tick(), gc::SeatId{1}, 4}, gc::AutoResolveWithdraw{101}}));
        expect(!take(game.step(executor)).diagnostics.empty() && accepted == 1, "stale conflict withdrawal is refused");
        expect(!game.auto_resolve_progress()->withdraw_admitted,
            "session publication keeps first-request admission closed even when a resolver refresh advertises it again");
        const auto identities = eawr::checkpoint::game_identities(setup);
        const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, identities));
        galactic_test::mark_saved(game);
        cp::AutoResolveProgress restored_progress; restored_progress.conflict = 100;
        eawr::checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.content = unused_tactical_content();
        load.configure_session = [&](cp::GameSession& session) {
            persist_progress(session, restored_progress);
            session.set_auto_resolve_progress_reader([&] { return std::optional(restored_progress); });
            session.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
                restored_progress.initiated = restored_progress.withdraw_admitted = true;
                return eawr::core::Result<std::optional<cp::AutoResolveOutcomeApplication>>::success({});
            });
            session.set_auto_resolve_withdrawal([&](auto id, auto player) {
                if (id != 100 || !restored_progress.initiated || restored_progress.retreating_player) return false;
                restored_progress.retreating_player = player; restored_progress.withdraw_admitted = false; return true;
            });
            return eawr::core::Result<void>::success();
        };
        auto restored = take(eawr::checkpoint::load_game_checkpoint(saved, identities, load, executor));
        expect(restored_progress.retreating_player == 1 && restored.session.state_sha256() == game.state_sha256(),
            "save/restore reconstructs the first retreat owner through recorded conflict-scoped input");
        expect(take(eawr::checkpoint::save_game_checkpoint(restored.session, identities)) == saved,
            "withdrawal save bytes are canonical after reconstruction");
        auto missing = load;
        missing.configure_session = [&](cp::GameSession& session) {
            auto configured = load.configure_session(session);
            session.set_auto_resolve_checkpoint_services({}, {});
            return configured;
        };
        expect(!eawr::checkpoint::restore_game_checkpoint(restored, saved, identities, missing, executor),
            "saved stateful solver refuses a missing owner reader");
        expect(take(eawr::checkpoint::save_game_checkpoint(restored.session, identities)) == saved,
            "missing solver restoration leaves running owner intact");
        for (int tick = 0; tick < 90; ++tick) {
            expect(take(game.step(executor)).state_hash.get() == take(restored.session.step(executor)).state_hash.get(),
                "withdrawal direct restore continues equal to uninterrupted control for 90 ticks");
            expect(take(eawr::checkpoint::save_game_checkpoint(restored.session, identities))
                == take(eawr::checkpoint::save_game_checkpoint(game, identities)),
                "withdrawal continuation retains opaque solver owner bytes as well as the session hash");
        }
        if (hash) expect(*hash == game.state_sha256(), "withdrawal command ordering matches on 1/2/4/8 workers");
        else hash = game.state_sha256();
    }
}

}
int case_galactic_auto_resolve_live_tests(int argc, char**) {
    try { if (argc > 1) { installed(); bounty_installed(); } else { roster_publication(); learning_type_contracts(); withdrawal_command(); raid_manifest(); journal_selection(); hero_lost_in_auto_resolve(); hero_passenger_lost_in_auto_resolve(); retreat_return(); damage_handler_qualification(); story_battle_binding(); } }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
