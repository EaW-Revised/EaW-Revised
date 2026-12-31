#include "../support/result.hpp"
#include "ai_campaign_stock_private.hpp"
#include "galactic_support.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "galactic_ai_battle_listener.hpp"
#include "eawr/campaign/mp_lobby_catalog.hpp"
#include "eawr/campaign/auto_resolve_solver.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/platform/degradation_summary.hpp"
#include "eawr/platform/live_story_feed.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../apps/viewer/src/galactic/story_text_state.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <new>
#include "eawr/sim/replay.hpp"
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace galactic_campaign_stock_test {
using namespace galactic_test;
namespace cp = eawr::campaign;
namespace ck = eawr::checkpoint;
namespace auth = eawr::script::authoritative;
namespace ga = eawr::script::foc::galactic_ai;
namespace {
using eawr::testing::result_code_space_value::must;

ck::GameLoadOptions::GalacticSchedulers schedulers() {
    auth::SessionConfig config; config.galactic_clock = true; config.tick_duration = {1, 30};
    return {must(auth::ScriptScheduler::create(config, {})), must(auth::ScriptScheduler::create(config, {}))};
}
class ExternalFixture final : public ga::TrackedStateContributor {
public:
    explicit ExternalFixture(std::string key = "TEST_EXTERNAL") : key_(std::move(key)) {}
    std::uint8_t value{1}; bool fail_once{};
    std::function<void()> on_restore; // observes what the composed restore has restored by the time this owner restores
    void set(std::uint8_t next) { value = next; mark_state_changed(); }
    void refuse_capture() { refuse_capture_ = true; mark_state_changed(); }
    eawr::core::Result<ga::NativeState> capture() const override {
        if (refuse_capture_) {
            refuse_capture_ = false;
            eawr::core::Diagnostic error; error.code = "TEST-EXTERNAL"; error.message = "external capture refuses once";
            return eawr::core::Result<ga::NativeState>::failure(std::move(error));
        }
        ga::NativeState state; state.components.emplace(key_, std::vector<std::uint8_t>{value});
        return eawr::core::Result<ga::NativeState>::success(std::move(state));
    }
    eawr::core::Result<void> restore(const ga::NativeState& state) override {
        if (on_restore) on_restore();
        const auto at = state.components.find(key_);
        if (at != state.components.end() && at->second.size() == 1) {
            value = at->second.front(); mark_state_changed();
            if (!fail_once) return eawr::core::Result<void>::success();
        }
        fail_once = false;
        eawr::core::Diagnostic error; error.code = "TEST-EXTERNAL"; error.message = "external fixture refuses after partial write";
        return eawr::core::Result<void>::failure(std::move(error));
    }
    eawr::core::Result<std::string> state_hash() const override { return ga::native_state_hash(must(capture())); }
private:
    std::string key_; mutable bool refuse_capture_{};
};
} // namespace

void qualified_safety_contracts() {
    std::vector<std::optional<bool>> baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        ga::QualifiedFreestore retained;
        ga::FreestoreFacts facts; facts.object.id = 20; facts.object.type = facts.current_type = 1000;
        facts.object.owner = 1; facts.object.planet = 1; facts.object.transport = true;
        facts.parent = 11; facts.qualified = true; facts = ga::ordinary_freestore_birth(facts);
        must(retained.update(facts)); const std::array offers{facts.object.id}; must(retained.initialize(1, offers));
        expect(must(retained.reserve(1, facts.object.id, 7)), "qualified safety retains an actual reservation");
        const auto raw = retained.encode(); const auto source = must(retained.publish(executor));
        const std::array traits{ga::FreestoreType{1000, ga::FreestoreKind::unit, true}};
        std::vector<std::optional<bool>> results;
        for (unsigned scenario = 0; scenario != 9; ++scenario) {
            auto setup = galactic::synthetic_galaxy({42, 2, 2, 1, 1, true, false});
            setup.planets.front().owner = scenario == 1 || scenario == 8 ? 2 : 1;
            galactic::PoliticalControlSetup control; control.max_ground_forces = 3;
            control.relations.push_back({1, 2, scenario == 8});
            galactic::ControlPlanet surface; surface.planet = 1; surface.surface_accessible = scenario != 2;
            if (scenario == 3) for (eawr::sim::EntityId id = 30; id != 33; ++id) {
                galactic::SurfaceForce unit; unit.id = id; unit.type = 1000; unit.owner = 1; surface.landed.push_back(unit);
            }
            if (scenario == 4 || scenario == 8) {
                galactic::SurfaceForce unit; unit.id = 30; unit.type = 1000; unit.owner = 2; surface.landed.push_back(unit);
            }
            control.planets.push_back(surface);
            const galactic::GalacticSnapshot snapshot(1, {}, setup.players, setup.planets, {}, {}, {},
                std::nullopt, std::nullopt, {}, std::nullopt, {}, std::nullopt, std::nullopt,
                scenario == 5 || scenario == 6 ? std::nullopt : std::optional{control});
            auto published = std::make_shared<ga::FreestorePool>(*source);
            published->objects.front().safe = true; // Missing input must clear even a stale derived answer.
            if (scenario == 6) published->objects.front().transit = true;
            if (scenario == 7) published->objects.front().directly_parented_to_planet = true;
            must(ga::prepare_freestore_safety(*published, snapshot, traits, executor));
            std::optional<bool> expected{};
            if (scenario != 5) expected.emplace(scenario == 0 || scenario >= 6);
            results.push_back(published->objects.front().safe);
            expect(results.back() == expected, "WGA-30 qualified safety uses actual alliance, surface, transport owners and authored capacity");
            expect(retained.encode() == raw && !source->objects.front().safe && retained.contains(1, 20)
                && retained.reservations(1)->at(20) == 7 && published->reservations == source->reservations,
                "derived safety publication changes no raw facts, membership, reservations or archive bytes");
            auth::ModuleManifest manifest;
            const std::string code = expected ? (*expected
                ? "function ReadSafety() local a,b=SafetyArgs(); assert(a.Is_Unit_Safe(b)==true) end"
                : "function ReadSafety() local a,b=SafetyArgs(); assert(a.Is_Unit_Safe(b)==false) end")
                : "function ReadSafety() local a,b=SafetyArgs(); a.Is_Unit_Safe(b) end";
            must(manifest.add("Safety.lua", code)); auth::SessionConfig config; config.galactic_clock = true;
            auto scripts = must(auth::ScriptScheduler::create(config, std::move(manifest)));
            const auth::ValueList args{auth::Value{auth::Handle{ga::handle_galactic_freestore, 1}},
                auth::Value{auth::Handle{eawr::script::foc::handle_game_object, 20}}};
            must(scripts.register_binding("SafetyArgs", [args](auto&, const auto&) { return eawr::core::Result<auth::ValueList>::success(args); }));
            auto input = std::make_shared<ga::FreestoreInput>(); input->pool = published;
            must(ga::register_freestore_bindings(scripts, input)); must(scripts.create_instance(1, "Safety.lua"));
            auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
            event.kind = auth::ScriptEvent::Kind::call; event.name = "ReadSafety"; must(scripts.submit_event(event));
            const auto report = must(scripts.service(executor));
            expect(expected ? report.diagnostics.empty() : report.diagnostics.size() == 1
                && report.diagnostics.front().code == auth::codes::missing_api,
                "actual qualified Lua Is_Unit_Safe publishes known true/false or named unavailable input");
            expect(report.commands.empty(), "qualified safety query emits no mutation");
        }
        if (baseline.empty()) baseline = results; else expect(results == baseline, "qualified safety answers match on 1/2/4/8 workers");
    }
}

void no_source_transit_contracts() {
    std::map<std::string, std::vector<std::uint8_t>, std::less<>> baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = galactic::synthetic_galaxy({42, 2, 2, 1, 1, true, false});
        const auto f = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
        setup.rules.maximum_fleet_movement_distance = f(1000); setup.rules.fiscal_cycle_frames = 10000;
        for (auto& seat : setup.seats) { seat.kind = galactic::SeatKind::ai; seat.human_side_id = 0; }
        setup.movement.emplace(); setup.movement->mode_modifier = f(1);
        setup.player_economy.emplace(); setup.fiscal.emplace(); setup.production.emplace();
        setup.census.emplace(); setup.fleet_control.emplace(); setup.production->maximum_human_queue = 1;
        for (const auto& player : setup.players) {
            const bool human = std::any_of(setup.seats.begin(), setup.seats.end(), [&](const auto& seat) {
                return seat.player == player.player_id && seat.kind == galactic::SeatKind::human;
            });
            galactic::GalacticPlayerEconomy economy; economy.player = player.player_id;
            setup.player_economy->players.push_back(economy);
            setup.fiscal->players.push_back({player.player_id, false, eawr::sim::math::Fixed::from_integer(1).value()});
            setup.production->players.push_back({player.player_id, human, !human, human, {}, {}, {}, {}, {}, {}});
            setup.census->players.push_back({player.player_id, 0, false, {}});
            setup.movement->players.push_back({player.player_id, f(1), f(1), false});
            for (const auto& planet : setup.planets) setup.movement->access.push_back({player.player_id, planet.id, true, false});
        }
        std::set<galactic::TypeId> types;
        for (const auto& fleet : setup.fleets) {
            const auto type = fleet.members.front().type; types.insert(type);
            setup.census->objects.push_back({fleet.id, type, fleet.owner, fleet.orbit, fleet.orbit, false, false, type});
            for (const auto& member : fleet.members) {
                types.insert(member.type);
                setup.census->objects.push_back({member.id, member.type, fleet.owner, fleet.orbit, fleet.id, false, false, member.type});
            }
        }
        for (const auto type : types) {
            setup.census->types.push_back({type, {}}); setup.fleet_control->types.push_back({type, false, true, false});
            setup.movement->types.push_back({type, f(1), f(100), 0, true, false, false, false});
        }
        for (const auto& planet : setup.planets) {
            setup.fiscal->planets.push_back({planet.id, {}});
            galactic::PlanetProduction row; row.planet = planet.id; setup.production->planets.push_back(row);
            setup.movement->planets.push_back({planet.id, f(1), false});
        }
        std::sort(setup.census->objects.begin(), setup.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        auto world = must(galactic::GalacticSession::create(setup));
        must(world.step(executor));
        const auto stationary = world.snapshot();
        const auto fleet = world.snapshot()->fleets().front(); const auto actor = fleet.members.front();
        const auto destination = world.snapshot()->planets().back().id;
        expect(must(world.admit_native_fleet(fleet.owner, galactic::MoveFleet{fleet.id, {fleet.orbit, destination}, {}})).admitted,
            "no-source contract enters actual native fleet transit");
        expect(world.snapshot()->fleets().front().motion.transit.has_value(), "native fleet is actually in transit");
        const auto records = world.snapshot()->actor_records();
        const auto parent = std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.id == fleet.id; });
        expect(parent != records.end() && !parent->container && !parent->planet, "departed fleet has an actual absent source parent");
        ga::NativeActions actions(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {}, {}, &executor);
        ga::FreestoreFacts facts; facts.object.id = actor.id; facts.object.type = facts.current_type = actor.type;
        facts.object.owner = fleet.owner; facts.parent = fleet.id; facts.qualified = true;
        facts = ga::ordinary_freestore_birth(facts); facts.enroute = facts.object.transit = true;
        std::size_t permission_reads{}; bool permit = true;
        const cp::GalacticAiUsability usable = [&](auto, const auto&, auto source) {
            ++permission_reads; expect(source == fleet.orbit, "source permission receives the actual containing planet");
            return eawr::core::Result<bool>::success(permit);
        };
        auto input = must(cp::read_stock_galactic_ai_freestore_move(usable, fleet.owner, facts, *world.snapshot()));
        expect(input.actor_valid && input.source_ai_usable && !input.grandparent && permission_reads == 0,
            "WGA-400..404 no-source helper reads no permission or containment before transit refusal");
        auto sourced = facts; sourced.object.planet = fleet.orbit; sourced.enroute = false; sourced.tracked_movement = true;
        input = must(cp::read_stock_galactic_ai_freestore_move(usable, fleet.owner, sourced, *stationary));
        expect(input.source_ai_usable && permission_reads == 1, "known source permission still precedes transit refusal");
        permit = false; input = must(cp::read_stock_galactic_ai_freestore_move(usable, fleet.owner, sourced, *stationary));
        expect(!input.source_ai_usable && permission_reads == 2, "source restriction is retained for transit actors");
        expect(!cp::read_stock_galactic_ai_freestore_move({}, fleet.owner, sourced, *stationary),
            "known source with missing permission provider remains an explicit refusal");
        auto& retained = actions.qualified_freestore(); must(retained.update(facts));
        const std::array offers{actor.id}; must(retained.initialize(fleet.owner, offers));
        expect(must(retained.reserve(fleet.owner, actor.id, 7)), "transit actor retains an actual offered reservation");
        actions.bind_admission_gate([] { return false; });
        actions.bind_freestore_movement([&](auto player, const auto& row, const auto& snapshot) {
            return cp::read_stock_galactic_ai_freestore_move(usable, player, row, snapshot);
        });
        actions.bind_freestore_path([](auto, const auto&, auto, auto) -> eawr::core::Result<ga::NativeActions::FreestorePathInput> {
            throw std::runtime_error("transit refusal must precede route/launch/split/block");
        }, [] { return false; });
        expect(must(actions.preflight_freestore_move(retained, fleet.owner, actor.id, fleet.orbit)) == ga::NativeActions::FreestoreMove::refused,
            "no-source transit refuses even a destination matching its previous source");
        const auto before = world.state_sha256(); const auto frontier = world.next_entity_id();
        auth::ModuleManifest manifest;
        must(manifest.add("Transit.lua", "function Refused() local a,b,c=MoveArgs() assert(a.Move_Object(b,c)==false) end"));
        auth::SessionConfig config; config.galactic_clock = true;
        auto scripts = must(auth::ScriptScheduler::create(config, std::move(manifest)));
        const auth::ValueList args{auth::Value{auth::Handle{ga::handle_galactic_freestore, fleet.owner}},
            auth::Value{auth::Handle{eawr::script::foc::handle_game_object, actor.id}},
            auth::Value{auth::Handle{eawr::script::foc::handle_game_object, fleet.orbit}}};
        must(scripts.register_binding("MoveArgs", [args](auto&, const auto&) { return eawr::core::Result<auth::ValueList>::success(args); }));
        auto free = std::make_shared<ga::FreestoreInput>(); free->pool = must(retained.publish(executor));
        must(ga::register_freestore_bindings(scripts, free)); must(scripts.set_immediate_effect_host(actions.immediate_host({}, 16), 1));
        must(scripts.create_instance(1, "Transit.lua"));
        auth::ScriptEvent event; event.key = {1, auth::first_simulation_producer, 1, 0}; event.target = 1;
        event.kind = auth::ScriptEvent::Kind::call; event.name = "Refused"; must(scripts.submit_event(event));
        const auto report = must(scripts.service(executor));
        expect(report.diagnostics.empty() && report.commands.empty() && actions.freestore_move_refusals() == 0
            && actions.movements().empty() && permission_reads == 2 && world.state_sha256() == before && world.next_entity_id() == frontier,
            "sourced native Lua false creates no move, IDs, missing-reader count or permission reads");
        expect(retained.contains(fleet.owner, actor.id) && retained.reservations(fleet.owner)->at(actor.id) == 7,
            "WGA-404 native transit refusal preserves offered membership and its reservation");
        actions.bind_freestore_validation([&world, &retained, actor, fleet](const ga::QualifiedFreestore& restored) {
            const auto current = world.snapshot()->current_type(actor.id);
            const auto* facts = restored.facts(actor.id);
            if (!current || current.value() != actor.type || !facts || !facts->qualified
                || facts->object.owner != fleet.owner || facts->parent != fleet.id
                || restored.encode() != retained.encode())
                throw std::runtime_error("transit restore lost reconstructed actor, membership or reservation facts");
            return eawr::core::Result<void>::success();
        });
        const auto saved = must(actions.capture());
        if (baseline.empty()) baseline = saved.components; else expect(saved.components == baseline, "no-source native bytes are equal on 1/2/4/8");
        must(actions.restore(saved)); expect(must(actions.capture()).components == saved.components, "transit refusal archive round trip is exact");
    }
}

void nested_actor_facts_contracts() {
    namespace ai = eawr::script::foc::ai;
    const auto f = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    auto content = std::make_shared<ai::GalacticSelectionContent>();
    for (const auto id : {1U, 2U, 3U, 4U, 100U, 101U}) {
        auto type = std::make_shared<eawr::units::GalacticType>();
        type->ground_company_member = false; type->squadron_member = id == 3;
        if (id == 1 || id == 2) type->behavior = {"FLEET"};
        if (id == 4) type->behavior = {"TRANSPORT"};
        content->types[id].original = std::move(type);
    }
    const auto members = cp::freestore_member_qualifier(content);
    std::string baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = galactic::synthetic_galaxy({42, 2, 2, 0, 0, true, false});
        const auto neutral = setup.players.back().player_id + 1;
        setup.players.push_back({neutral, neutral, 0}); // explicit synthetic neutral control owner
        for (auto& seat : setup.seats) { seat.kind = galactic::SeatKind::ai; seat.human_side_id = 0; }
        setup.planets[0].position = {}; setup.planets[1].position = {f(12), {}, {}};
        setup.rules.maximum_fleet_movement_distance = f(12);
        setup.fleets = {{10, 1, 1, {{20, 2}}}};
        setup.fleet_control.emplace(); setup.fleet_control->types = {{1, false, true, false}, {2, false, true, true},
            {3, false, true, false}, {4, true, true, true}};
        setup.movement.emplace(); auto& movement = *setup.movement; movement.mode_modifier = f(1);
        movement.types = {{1, f(1), {}, 0, true, false, false, false},
            {2, {}, {}, 0, false, false, true, false}, {3, f(1), {}, 0, true, false, false, false},
            {4, f(1), {}, 0, false, false, false, false, true}};
        movement.contents = {{20, {{30, 3}}}, {40, {}}};
        setup.census.emplace(); setup.census->types = {{1, {}}, {2, {}}, {3, {}}, {4, {}}, {100, {}}, {101, {}}};
        setup.census->objects = {{1, 100, 1, 1, 0, false, false, 100, 0, galactic::ActorCombatRole::ordinary},
            {2, 101, 2, 2, 0, false, false, 101, 0, galactic::ActorCombatRole::ordinary},
            {10, 1, 1, 1, 1, false, false, 1, 0, galactic::ActorCombatRole::fleet},
            {20, 2, 1, 1, 10, false, false, 2, 0, galactic::ActorCombatRole::fleet},
            {30, 3, 1, 1, 20, false, false, 3, 0, galactic::ActorCombatRole::ordinary},
            {40, 4, 1, 1, 1, false, false, 4, 0, galactic::ActorCombatRole::transport}};
        setup.control.emplace(); auto& control = *setup.control;
        control.change_seconds = f(7); // same named synthetic duration as control contracts
        control.max_ground_forces = 3;
        control.types = {{1, 0, false, false}, {2, 0, false, false}, {3, 1, false, false}, {4, 0, false, true}};
        for (const auto& player : setup.players)
            control.players.push_back({player.player_id, player.player_id == neutral,
                player.player_id != neutral, player.faction_id});
        for (const auto& player : setup.players) for (const auto& other : setup.players)
            control.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id});
        for (const auto& planet : setup.planets) {
            galactic::ControlPlanet surface; surface.planet = planet.id; surface.surface_accessible = true;
            const auto original = std::find_if(setup.census->objects.begin(), setup.census->objects.end(),
                [&](const auto& actor) { return actor.id == planet.id; });
            surface.type = original->original_type; surface.ground_base = {planet.owner, 1};
            if (planet.id == 1) surface.landed = {{40, 4, 1}};
            control.planets.push_back(std::move(surface));
        }
        for (const auto& route : setup.routes) control.routes.push_back({route.id, {}});
        setup.production.emplace(); setup.production->maximum_human_queue = 1;
        setup.rules.fiscal_cycle_frames = 10000;
        setup.fiscal.emplace(); setup.player_economy.emplace();
        for (const auto& player : setup.players) {
            movement.players.push_back({player.player_id, f(1), f(1), false});
            setup.census->players.push_back({player.player_id, 0, false, {}});
            setup.production->players.push_back({player.player_id, false, true, false, {}, {}, {}, {}, {}, {}});
            setup.fiscal->players.push_back({player.player_id, false, f(1)});
            setup.player_economy->players.push_back({player.player_id, {}, {}});
            for (const auto& planet : setup.planets) movement.access.push_back({player.player_id, planet.id, true, false});
        }
        for (const auto& planet : setup.planets) {
            movement.planets.push_back({planet.id, f(1), false});
            galactic::PlanetProduction production{}; production.planet = planet.id;
            setup.production->planets.push_back(production); setup.fiscal->planets.push_back({planet.id, {}});
        }
        auto world = must(galactic::GalacticSession::create(setup));
        must(world.step(executor));
        const auto stationary = must(cp::read_stock_galactic_ai_actor_facts(*content, members, *world.snapshot(), 30));
        expect(stationary.parent == 20 && !stationary.parent_is_planet && stationary.current_type_member
            && stationary.object.planet == 1 && !stationary.enroute && !stationary.object.transit,
            "nested actor facts retain literal parent and actual stationary root-fleet location");
        const auto landed = must(cp::read_stock_galactic_ai_actor_facts(*content, members, *world.snapshot(), 40));
        expect(landed.object.transport && landed.parent == 1 && landed.parent_is_planet
            && landed.object.directly_parented_to_planet && landed.object.planet == 1
            && !landed.enroute && !landed.object.transit && landed.object.safe == true,
            "actual landed transport retains its literal planet parent and safe stationary location");
        expect(must(world.admit_native_fleet(1, galactic::MoveFleet{10, {1, 2}, {}})).admitted,
            "nested actor contract enters actual native transit");
        const auto moving = must(cp::read_stock_galactic_ai_actor_facts(*content, members, *world.snapshot(), 30));
        expect(moving.parent == 20 && moving.current_type_member && moving.object.planet == 0
            && moving.enroute && moving.object.transit, "nested actor facts inherit actual transit without flattening the parent");
        const auto trace = world.state_sha256();
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "nested actor/transit state equals on 1/2/4/8 workers");
    }
}

void actor_parent_depth_contracts() {
    namespace ai = eawr::script::foc::ai;
    auto content = std::make_shared<ai::GalacticSelectionContent>();
    for (const auto id : {2U, 3U}) {
        auto type = std::make_shared<eawr::units::GalacticType>();
        type->ground_company_member = false; type->squadron_member = id == 3;
        if (id == 2) type->behavior = {"FLEET"};
        content->types[id].original = std::move(type);
    }
    const auto members = cp::freestore_member_qualifier(content);
    const auto setup = galactic::synthetic_galaxy({42, 2, 2, 0, 0, true, false});
    for (const auto levels : {32U, 33U}) {
        // Exercise the immutable reader's defensive bound, independently of
        // native admission, which already rejects overdeep world input.
        auto records = std::make_shared<std::vector<galactic::CensusObject>>();
        auto movement = std::make_shared<galactic::MovementSetup>();
        for (unsigned level = 0; level < levels; ++level) {
            const auto id = eawr::sim::EntityId{100} + level;
            records->push_back({id, 2, 1, 1, level + 1 == levels ? 1 : id + 1,
                false, false, 2, 0, galactic::ActorCombatRole::fleet});
            movement->contents.push_back({id, {{level ? id - 1 : 200, level ? 2U : 3U}}});
        }
        records->push_back({200, 3, 1, 1, 100, false, false, 3, 0, galactic::ActorCombatRole::ordinary});
        const galactic::GalacticSnapshot snapshot(1, {}, setup.players, setup.planets, {}, {}, {},
            std::nullopt, std::nullopt, movement, std::nullopt, {}, std::nullopt, std::nullopt,
            std::nullopt, {}, {}, std::nullopt, std::nullopt, std::nullopt, {}, {}, std::nullopt,
            {}, std::nullopt, std::nullopt, std::nullopt, {}, 0, {}, records);
        const auto facts = cp::read_stock_galactic_ai_actor_facts(*content, members, snapshot, 200);
        if (levels == 32) expect(facts && facts.value().parent == 100 && facts.value().object.planet == 1,
            "actor facts accept the native 32-level parent boundary without flattening it");
        else expect(!facts && facts.error().code == "EAWR-GCAI-RUNTIME-0001"
            && facts.error().message.find("bounded literal fleet parent hierarchy") != std::string::npos,
            "overdeep immutable actor parents refuse with the named hierarchy capability");
    }
}

void sparse_actor_change_contracts() {
    using Change = galactic::GalacticSession::NativeActorChange;
    std::vector<std::uint8_t> baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        ga::QualifiedFreestore owner;
        ga::FreestoreFacts source;
        source.object.id = 10; source.object.type = 500; source.current_type = 501;
        source.object.owner = 1; source.object.planet = source.parent = 100;
        source.object.directly_parented_to_planet = source.parent_is_planet = true;
        source = ga::ordinary_freestore_birth(source); source.ai_usable = false;
        source.unit_ai = true;
        must(owner.update(source)); must(owner.initialize(1, {})); must(owner.initialize(2, {}));
        must(owner.set_prefer_ground(source.object.id, false));
        std::map<eawr::sim::EntityId, ga::FreestoreFacts> facts;
        for (const auto id : {10ULL, 20ULL, 21ULL, 22ULL, 23ULL, 24ULL, 30ULL}) {
            auto row = source; row.object.id = id; row.ai_usable = true;
            if (id == 24) row.object.owner = 3; // an owner without an initialized pool
            facts.emplace(id, row);
        }
        const cp::GalacticAiActorFactsReader reader = [&facts](auto id) {
            return eawr::core::Result<ga::FreestoreFacts>::success(facts.at(id));
        };
        const std::vector<Change> births{{Change::Kind::created, 20, 0, {}, {}, {}, {}, {}}, {Change::Kind::created, 21, 10, {}, {}, {}, {}, {}}};
        must(cp::apply_galactic_ai_actor_changes(owner, births, reader, executor));
        expect(owner.contains(1, 20) && !owner.contains(1, 21) && !owner.facts(21)->ai_usable,
            "ordinary birth offers once while generated actor inherits false source flag before admission");
        const auto before_refusal = owner.encode();
        facts.at(23).qualified = false;
        const std::vector<Change> refused{{Change::Kind::created, 22, 0, {}, {}, {}, {}, {}}, {Change::Kind::created, 23, 0, {}, {}, {}, {}, {}}};
        expect(!cp::apply_galactic_ai_actor_changes(owner, refused, reader, executor)
            && owner.encode() == before_refusal && !owner.facts(22),
            "a later unqualified event leaves all facts, membership and added callbacks unchanged");
        const std::vector<Change> missing_source{{Change::Kind::created, 30, 999, {}, {}, {}, {}, {}}};
        expect(!cp::apply_galactic_ai_actor_changes(owner, missing_source, reader, executor)
            && owner.encode() == before_refusal, "missing generated source refuses the whole creation batch");
        facts.at(10).object.owner = 2; facts.at(10).current_type = 502;
        facts.at(20).object.planet = facts.at(20).parent = 200;
        Change representation{Change::Kind::changed, 20, 0, {}, {}, {}, {}, {}}; representation.death_clone = true;
        const std::vector<Change> changed{{Change::Kind::changed, 10, 0, {}, {}, {}, {}, {}}, representation};
        must(cp::apply_galactic_ai_actor_changes(owner, changed, reader, executor));
        expect(owner.facts(10)->current_type == 502 && !owner.facts(10)->ai_usable && !owner.contains(2, 10),
            "owner/current representation changes preserve retained source flags instead of repeating birth defaults");
        expect(!owner.facts(10)->prefer_ground, "WGA-409 owner/current representation and return-location changes preserve false ground preference");
        expect(owner.contains(1, 20) && owner.facts(20)->parent == 200 && owner.facts(20)->death_clone,
            "raw flag and parent changes preserve membership until an actual removal event");
        const std::vector<Change> repeated_birth{{Change::Kind::created, 20, 0, {}, {}, {}, {}, {}}};
        const auto changed_bytes = owner.encode();
        const auto repeated = cp::apply_galactic_ai_actor_changes(owner, repeated_birth, reader, executor);
        expect(!repeated && owner.encode() == changed_bytes, "repeated birth cannot reset a retained actor");
        // #8765: the refusal names the actor and what the pool holds, so a long run's stop can be traced without a rerun.
        expect(!repeated && repeated.error().message.find("repeated birth (actor 20 type") != std::string::npos
            && repeated.error().message.find("change 1 of 1") != std::string::npos, "the repeated-birth refusal names the actor, its held facts and the change index");
        auto retained = *owner.facts(20); retained.tracked_movement = true; must(owner.update(retained));
        Change deleting{Change::Kind::changed, 20, 0, {}, {}, {}, {}, {}}; deleting.deleting = true;
        must(cp::apply_galactic_ai_actor_changes(owner, std::span(&deleting, 1), reader, executor));
        expect(owner.facts(20) && owner.facts(20)->deleting && owner.facts(20)->tracked_movement
            && !owner.contains(1, 20) && owner.additions(1).empty(),
            "delete-pending removes membership and queued additions while retaining flags and actual block state until native retirement");
        // #6378: a world script's AI-usage writes ride `changed` notifications; the AI applies them when they reach it, in order
        // with the births of the same batch (Spawn_Unit then Prevent_AI_Usage on the new object).
        facts.at(23).qualified = true;
        Change spawned_prevented{Change::Kind::changed, 22, 0, {}, {}, {}, true, {}};
        const std::vector<Change> spawn_then_prevent{{Change::Kind::created, 22, 0, {}, {}, {}, {}, {}}, spawned_prevented,
            {Change::Kind::created, 23, 0, {}, {}, {}, {}, {}}};
        must(cp::apply_galactic_ai_actor_changes(owner, spawn_then_prevent, reader, executor));
        expect(owner.facts(22) && !owner.contains(1, 22) && owner.facts(22)->ai_usable && owner.contains(1, 23),
            "Prevent_AI_Usage after Spawn_Unit removes the new actor from its pool (no false flag write); the next birth is offered");
        Change allowed{Change::Kind::changed, 22, 0, {}, {}, {}, false, {}};
        must(cp::apply_galactic_ai_actor_changes(owner, std::span(&allowed, 1), reader, executor));
        expect(owner.contains(1, 22), "Prevent_AI_Usage(false) offers the actor again");
        Change preferred{Change::Kind::changed, 22, 0, {}, {}, {}, {}, true};
        must(cp::apply_galactic_ai_actor_changes(owner, std::span(&preferred, 1), reader, executor));
        expect(owner.facts(22)->prefer_ground, "Set_Prefer_Ground_Over_Space reaches a unit-AI actor's facts");
        const std::vector<Change> no_pool{{Change::Kind::created, 24, 0, {}, {}, {}, {}, {}}, {Change::Kind::changed, 24, 0, {}, {}, {}, true, {}}};
        must(cp::apply_galactic_ai_actor_changes(owner, no_pool, reader, executor));
        expect(owner.facts(24) && owner.facts(24)->ai_usable, "an uninitialized pool defers its membership write to world-fact seeding");
        // A refused order can leave the pool without an actor its stage was told is gone (an emptied fleet).
        owner.lost(23);
        const std::vector<Change> kept{{Change::Kind::changed, 23, 0, {}, {}, {}, {}, {}}};
        must(cp::apply_galactic_ai_actor_changes(owner, kept, reader, executor));
        expect(owner.facts(23) && owner.contains(1, 23) && !owner.was_lost(23),
            "an actor the world kept after a reported loss is admitted and offered again");
        galactic::CensusObject world_actor; world_actor.id = 24; world_actor.owner = 3;
        world_actor.story_prevent_ai_usage = true; world_actor.story_prefer_ground = false;
        const std::array<galactic::CensusObject, 1> world_actors{world_actor};
        const std::array<eawr::sim::EntityId, 1> offers{24};
        ga::QualifiedFreestore missing_actor;
        expect(!cp::initialize_freestore_with_world_usage(missing_actor, 3, {}, world_actors)
            && !missing_actor.initialized(3), "missing world-fact actor refuses initialization without losing the write");
        auto tracked = owner.clone({}, true); std::size_t tracked_writes{};
        tracked.set_intent_sink([&](auto) { ++tracked_writes; });
        must(cp::initialize_freestore_with_world_usage(tracked, 3, offers, world_actors));
        expect(tracked_writes >= 3, "late pool initialization publishes its tracked membership and fact writes");
        must(cp::initialize_freestore_with_world_usage(owner, 3, offers, world_actors));
        expect(owner.initialized(3) && !owner.contains(3, 24) && !owner.facts(24)->prefer_ground,
            "a pool initialized later takes the retained world prevent and preference facts");
        const auto usage_bytes = owner.encode();
        Change ghost{Change::Kind::changed, 777, 0, {}, {}, {}, true, {}};
        must(cp::apply_galactic_ai_actor_changes(owner, std::span(&ghost, 1), reader, executor));
        expect(owner.encode() == usage_bytes, "an AI-usage write for an actor the AI does not hold has no effect and reads no facts");
        Change lost_with_write{Change::Kind::lost, 22, 0, {}, {}, {}, true, {}};
        expect(!cp::apply_galactic_ai_actor_changes(owner, std::span(&lost_with_write, 1), reader, executor) && owner.encode() == usage_bytes,
            "a loss notification never carries an AI-usage write");
        const std::vector<Change> loss{{Change::Kind::lost, 20, 0, {}, {}, {}, {}, {}}};
        must(cp::apply_galactic_ai_actor_changes(owner, loss, reader, executor));
        expect(!owner.facts(20) && !owner.contains(1, 20), "actual loss retires both actor facts and retained membership");
        const auto bytes = owner.encode();
        if (baseline.empty()) baseline = bytes;
        expect(bytes == baseline, "sparse event preparation and ordered commit are equal on 1/2/4/8 workers");
    }
}

// Supporting real native-owner transport contract. The declared return records
// exercise the adapter; they are not installed opponent or tactical outcome proof.
void free_fleet_signal_contracts() {
    std::string baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::string trace;
        for (unsigned scenario = 0; scenario < 4; ++scenario) {
            auto setup = galactic::synthetic_galaxy({42, 2, 2, 1, 1, true, false});
            // Qualify the native destination graph at the authored synthetic
            // spacing; global deferral still must precede every route read.
            setup.rules.maximum_fleet_movement_distance = must(eawr::sim::math::subtract(
                setup.planets.back().position.x, setup.planets.front().position.x));
            auto world = must(galactic::GalacticSession::create(setup)); must(world.step(executor));
            const auto fleet = world.snapshot()->fleets().front(); const auto actor = fleet.members.front();
            const auto destination = world.snapshot()->planets().back().id;
            auto actions = std::make_shared<ga::NativeActions>(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(),
                ga::NativeActions::Placement{}, std::map<galactic::PlayerId, eawr::sim::math::Fixed>{});
            ga::FreestoreFacts facts; facts.object.id = actor.id; facts.object.type = actor.type;
            facts.object.owner = fleet.owner; facts.object.planet = fleet.orbit; facts.parent = fleet.id;
            facts.current_type = actor.type; facts.qualified = true;
            must(actions->qualified_freestore().update(ga::ordinary_freestore_birth(facts)));
            const std::array offers{actor.id}; must(actions->qualified_freestore().initialize(fleet.owner, offers));
            actions->bind_admission_gate([] { return false; });
            actions->bind_freestore_movement([&](auto player, const auto& row, const auto& snapshot) {
                ga::NativeActions::FreestoreMoveInput input; input.actor_valid = player == fleet.owner && row.object.id == actor.id
                    && std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& retained) { return retained.id == fleet.id; });
                input.source_ai_usable = true; input.grandparent = fleet.orbit;
                return eawr::core::Result<ga::NativeActions::FreestoreMoveInput>::success(input);
            });
            actions->bind_freestore_path([](auto, const auto&, auto, auto) -> eawr::core::Result<ga::NativeActions::FreestorePathInput> {
                throw std::runtime_error("pending global conflict must defer before any route read");
            }, [] { return true; });
            expect(must(actions->admit_freestore_move(fleet.owner, actor.id, destination)), "real free native request registers while globally deferred");
            const auto request = actions->movements().begin()->first;
            const auto listener = ga::retained_movement_battle_listener(actions, {}, std::function<auth::ScriptScheduler*()>{[] { return nullptr; }});
            cp::ConflictRecord conflict; conflict.id = 100000; conflict.planet = fleet.orbit;
            conflict.invader = fleet.owner; conflict.defender = 2; conflict.forces = {{actor.id, actor.type, fleet.owner, fleet.id}};
            must(listener(cp::galactic_ai_battle_facts({cp::GalacticAiBattleKind::entered, 1, conflict, *world.snapshot(), {}, false})));
            expect(!actions->movements().at(request).advance_requested && !actions->movements().at(request).finished,
                "fleet-subject begin clears both flags without TaskForce owners");
            cp::BattleResult returned; returned.conflict = conflict.id; returned.winner = fleet.owner;
            returned.forces = {{actor.id, scenario == 1 ? cp::ForceDisposition::retreated : cp::ForceDisposition::survived}};
            if (scenario == 1) returned.retreat_player = fleet.owner;
            conflict.layer = cp::BattleLayer::land;
            const auto before_ground = must(actions->capture());
            must(listener(cp::galactic_ai_battle_facts({cp::GalacticAiBattleKind::returned, 2, conflict, *world.snapshot(), &returned, true})));
            expect(must(actions->capture()).components == before_ground.components, "ground return never forwards a free space signal");
            conflict.layer = cp::BattleLayer::space;
            expect(!actions->invalidate_freestore_actor(request, fleet.id + 1000)
                && must(actions->capture()).components == before_ground.components, "wrong actor subject refuses without changing block");
            auto unrelated = conflict; unrelated.forces.front().parent = fleet.id + 1000;
            must(listener(cp::galactic_ai_battle_facts({cp::GalacticAiBattleKind::returned, 2, unrelated, *world.snapshot(), &returned, false})));
            expect(must(actions->capture()).components == before_ground.components, "unrelated same-planet fleet return leaves the block unchanged");
            if (scenario >= 2) { const std::array lost{actor.id}; must(world.apply_battle_losses(lost)); returned.forces.front().disposition = cp::ForceDisposition::destroyed; }
            if (scenario == 3) must(actions->retire_freestore_movement(actor.id, true));
            must(listener(cp::galactic_ai_battle_facts({cp::GalacticAiBattleKind::returned, 3, conflict, *world.snapshot(), &returned, false})));
            const auto& block = actions->movements().at(request);
            expect(block.advance_requested == (scenario != 3) && block.finished == (scenario != 0) && block.actor == (scenario ? 0 : fleet.id),
                "space end and early loss retirement preserve their advance flags while clearing invalid fleet actors");
            expect(actions->freestore_move_refusals() == 0, "fully bound native request has no silent unavailable refusal");
            if (scenario == 1) {
                const auto saved = must(actions->capture());
                ga::NativeActions restored(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
                restored.bind_freestore_validation([&world](const ga::QualifiedFreestore& retained) {
                    const auto view = world.snapshot();
                    for (const auto& [id, row] : retained.inventory())
                        if (std::none_of(view->fleets().begin(), view->fleets().end(), [&](const auto& fleet) {
                            return fleet.owner == row.object.owner && std::any_of(fleet.members.begin(), fleet.members.end(),
                                [&](const auto& member) { return member.id == id && member.type == row.object.type; });
                        })) throw std::runtime_error("declared signal fixture lost its actual selected actor");
                    return eawr::core::Result<void>::success();
                });
                restored.bind_admission_gate([] { return false; });
                restored.bind_freestore_path([](auto, const auto&, auto, auto) -> eawr::core::Result<ga::NativeActions::FreestorePathInput> {
                    throw std::runtime_error("global deferral must preserve pending retreat before route read");
                }, [] { return true; });
                must(restored.restore(saved));
                expect(must(restored.capture()).components == saved.components, "pending retreat archive preserves actor0/finished/requested-advance without initialization");
                // object.transit is derived from the actual live fleet (stationary under global deferral),
                // not from the tracked row, so qualify the expected copy from the real snapshot.
                const auto live = world.snapshot()->fleets();
                const auto live_fleet = std::find_if(live.begin(), live.end(), [&](const auto& value) { return value.id == fleet.id; });
                expect(live_fleet != live.end() && !live_fleet->motion.transit, "pending retreat leaves the actual fleet stationary under global deferral");
                auto untracked = *actions->qualified_freestore().facts(actor.id); untracked.tracked_movement = false;
                untracked.object.transit = !untracked.object.planet || untracked.enroute;
                must(actions->service_freestore_movement(fleet.owner, actor.id)); must(restored.service_freestore_movement(fleet.owner, actor.id));
                expect(*actions->qualified_freestore().facts(actor.id) == untracked,
                    "retreat cleanup clears only tracked membership and preserves live raw parent/location");
                expect(must(actions->capture()).components == must(restored.capture()).components,
                    "retreat cleanup clears only tracked membership and preserves live raw parent/location after restore");
            }
            trace += world.state_sha256() + must(actions->state_hash());
        }
        if (baseline.empty()) baseline = trace;
        expect(trace == baseline, "free begin/end/ground/retreat/loss owner bytes equal on1/2/4/8");
    }
}

namespace {
// Empty actor domain; actual production Runtime owners and world credit journal.
// Each successful sibling consumes the preceding owner's staged credit balance.
struct NativeIsolationFixture {
    struct Instance {
        galactic::GalacticSession* world{};
        cp::GalacticAiRuntimeView view;
        std::map<galactic::PlayerId, std::size_t> calls;
        std::function<auth::ScriptScheduler*()> battle_scripts;
    };
    std::shared_ptr<eawr::platform::ThreadWorkerAdapter> executor;
    galactic::GalacticSetup layout;
    std::shared_ptr<cp::GalacticAiRuntimeSetup> setup;
    eawr::platform::CampaignServiceConfiguration configuration;
    std::vector<std::shared_ptr<Instance>> instances;
    std::shared_ptr<std::array<std::uint64_t, 3>> fault_ticks = std::make_shared<std::array<std::uint64_t, 3>>();
    NativeIsolationFixture(std::size_t workers, std::set<galactic::PlayerId> faults, bool throws, bool after, bool published = false, bool late = false, bool infrastructure = false, bool staggered = false, bool body_write = false)
        : executor(std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers)),
          layout(galactic::synthetic_galaxy({.seed = 42, .planets = 3, .players = 3, .fleets_per_player = 0})),
          setup(std::make_shared<cp::GalacticAiRuntimeSetup>()) {
        const auto fixed = [](std::int64_t value) { return must(eawr::sim::math::Fixed::from_integer(value)); };
        layout.rules.maximum_fleet_movement_distance = fixed(0); layout.rules.fiscal_cycle_frames = 18000;
        layout.fleet_control.emplace(); layout.player_economy.emplace(); layout.fiscal.emplace(); layout.production.emplace();
        layout.fiscal->credit_cap_per_planet = fixed(1000); layout.production->maximum_human_queue = 1;
        for (auto& seat : layout.seats) { seat.kind = galactic::SeatKind::ai; seat.human_side_id = 0; }
        setup->executor = executor; setup->content = std::make_shared<eawr::script::foc::ai::GalacticSelectionContent>();
        setup->content_identity = std::string(64, 'b'); setup->immediate_instances = setup->immediate_requests = 16;
        setup->perception.seed = 42; setup->lifecycle.categories = {{"OFFENSIVE", 1}};
        setup->lifecycle.service_periods = {1, 1, 1, 1, 1, 1};
        if (staggered) setup->lifecycle.schedule = ga::standard_async_schedule;
        for (const auto& player : layout.players) {
            const auto id = player.player_id;
            layout.player_economy->players.push_back({id, fixed(100), fixed(1000), 1, 5});
            layout.fiscal->players.push_back({id, false, fixed(1)});
            galactic::ProductionPlayer builder; builder.player = id; builder.pay_as_you_go = builder.uses_population_cap = true;
            layout.production->players.push_back(builder);
            setup->perception.players.push_back({id, id, "FIXTURE", "NORMAL", false, true, false, 0});
            setup->lifecycle.players.push_back({id, "FIXTURE", "NORMAL", {}, {}});
        }
        for (const auto& planet : layout.planets) {
            layout.fiscal->planets.push_back({planet.id, {}});
            galactic::PlanetProduction location; location.planet = planet.id; location.target_owner = planet.owner;
            layout.production->planets.push_back(location);
            setup->perception.planets.push_back({planet.id, "P" + std::to_string(planet.id), planet.id, {}, {}, {}, {}, {}});
        }
        setup->lifecycle.xml = {
            {"data/xml/ai/players/fixture.xml", R"(<AIPlayerType><Name>Fixture</Name><Templates><Galactic>Default</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)"},
            {"data/xml/ai/templates/fixture.xml", R"(<AITemplates><Default><Budget><Offensive>One</Offensive></Budget></Default></AITemplates>)"},
            {"data/xml/ai/perceptualequations/fixture.xml", "<Equations><One>1</One></Equations>"},
            {"data/xml/difficultyadjustments.xml", R"(<Difficulty_Adjustments><Difficulty_Adjustment Name="Normal"/></Difficulty_Adjustments>)"}
        };
        for (const auto& [path, contents] : setup->lifecycle.xml) { static_cast<void>(contents); setup->lifecycle.xml_paths.push_back(path); }
        setup->modules = {{"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"}};
        if (late) {
            setup->lifecycle.xml["data/xml/ai/players/fixture.xml"] = R"(<AIPlayerType><Name>Fixture</Name><GalacticFreeStoreScript>Late</GalacticFreeStoreScript><Templates><Galactic>Default</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)";
            setup->modules.emplace("Data/Scripts/FreeStore/Late.lua", "Seen = 0\nfunction Base_Definitions() Seen = Seen + 1; NativeLateFixture() end\nfunction main() while true do coroutine.yield(true) end end\n");
            if (staggered) setup->modules["Data/Scripts/FreeStore/Late.lua"] =
                "function Base_Definitions() ServiceRate = 0; NativeLateFixture() end\n"
                "function main() while true do NativeLateFixture(); coroutine.yield(true) end end\n";
        }
        const auto late_faults = faults;
        must(cp::configure_galactic_ai_runtime(configuration, setup, [this, faults = std::move(faults), throws, after, published, late, infrastructure, body_write] {
            auto instance = std::make_shared<Instance>(); cp::GalacticAiRuntimeProviders providers;
            providers.execution_writers_tracked = true; // This fixture has no external execution writers.
            providers.execution_input = [](auto player, const auto& snapshot, const auto&, const auto&, const auto*) {
                ga::ExecutionRouteInput input; input.player = player;
                // The publication owner requires the complete live node domain,
                // even when this no-goal fixture offers no movement edges.
                for (const auto& planet : snapshot.planets())
                    input.planets.push_back({planet.id, planet.position, {}, {}, {}, true});
                return eawr::core::Result<ga::ExecutionRouteInput>::success(std::move(input));
            };
            providers.build_budgets = [](const auto&, const auto&, const auto&) {
                return eawr::core::Result<cp::GalacticAiRuntimeProviders::BuildBudgetPublication>::success(
                    std::make_shared<const std::vector<eawr::script::foc::ai::GalacticBudgetBuild>>());
            };
            providers.prepare_connectivity = [](const auto&, auto&, auto&, const auto&) {
                return eawr::core::Result<eawr::script::foc::ai::GalacticConnectivity>::success({});
            };
            providers.bind_actions = [instance](auto&, auto& world, auto&, auto, auto, auto) {
                instance->world = &world;
                return eawr::core::Result<void>::success();
            };
            providers.initialize_freestore = [instance, faults, throws, after, published, late, infrastructure, body_write](auto player, auto& actions, const auto&, const auto&) -> eawr::core::Result<void> {
                ++instance->calls[player];
                const auto fault = [&]() -> eawr::core::Result<void> {
                    if (published) (void)must(instance->world->set_technology({player, 2, false, false}));
                    if (throws && infrastructure) throw std::bad_alloc();
                    if (throws) throw std::runtime_error("injected native provider exception");
                    eawr::core::Diagnostic error; error.code = infrastructure ? std::string(eawr::sim::diagnostic_codes::worker_failure) : "NATIVE-PROVIDER-FIXTURE"; error.message = "injected native provider Result";
                    return eawr::core::Result<void>::failure(std::move(error));
                };
                if (!late && faults.contains(player) && !after) return fault();
                must(actions.qualified_freestore().initialize(player, {}));
                std::int64_t delta = 10;
                if (player > 1) for (const auto& account : actions.snapshot()->player_economy()->players)
                    if (account.player == player - 1) delta += account.credits.raw() / eawr::sim::math::Fixed::scale - 100;
                ga::ActionRequest cash; cash.kind = ga::ActionKind::give_money; cash.player = player;
                cash.amount = eawr::script::foc::ai::real(delta);
                (void)must(actions.admit(cash));
                // Negative control: a body that completes
                // without a fault but wrote the live world through the world handle instead of its shell. check_body_world only counts the write
                // (body_live_writes); the refusal comes from the publication latch the write trips (set_technology notes a native output).
                if (body_write && player == 1) (void)must(instance->world->set_technology({player, 2, false, false}));
                return !late && faults.contains(player) ? fault() : eawr::core::Result<void>::success();
            };
            if (late) providers.publish_freestore = [](const auto& actions, auto& input, const auto&, const auto& admitted) {
                auto published_pool = actions.qualified_freestore().publish(admitted);
                if (!published_pool) return eawr::core::Result<void>::failure(published_pool.error());
                input.pool = std::move(published_pool).value(); return eawr::core::Result<void>::success();
            };
            providers.freestore_types = {{1, ga::FreestoreKind::unit, false}};
            providers.prepare_child_scripts = [](auto, auto, auto) {
                cp::GalacticAiRuntimeProviders::ChildScripts result; result.parent_queries = [](const auto&) { return cp::GalacticParentQuery{}; };
                return eawr::core::Result<cp::GalacticAiRuntimeProviders::ChildScripts>::success(std::move(result));
            };
            providers.prepare_battle = [instance](auto, auto, auto scheduler) {
                instance->battle_scripts = std::move(scheduler);
                return cp::GalacticAiRuntimeProviders::BattleListener(
                [](const auto&) -> eawr::core::Result<void> { throw std::runtime_error("isolation fixture has no battles"); }); };
            providers.placement = [](const auto&, const auto&, auto) -> eawr::core::Result<galactic::GalacticSession::NativeForcePlacement> { throw std::runtime_error("isolation fixture has no placement"); };
            providers.shadow_placement = [](const auto&, const auto&, auto) -> eawr::core::Result<galactic::GalacticSession::NativeForcePlacement> { throw std::runtime_error("isolation fixture has no shadow placement"); };
            providers.observe = [this, instance](auto view) { instance->view = std::move(view); instances.push_back(instance); };
            return eawr::core::Result<cp::GalacticAiRuntimeProviders>::success(std::move(providers));
        }));
        if (late) {
            const auto binding = [late_faults, staggered, observed_ticks = fault_ticks](auth::BindingContext& context, const auth::ValueList&) {
                if (context.instance() <= 3 && late_faults.contains(static_cast<galactic::PlayerId>(context.instance()))
                    && (!staggered || context.tick() >= context.instance())) {
                    // Each chain writes its own observer slot, outside authoritative state.
                    (*observed_ticks)[context.instance() - 1] = context.tick();
                    context.issue_command(std::string(ga::verb_freestore_move), {});
                }
                return eawr::core::Result<auth::ValueList>::success({});
            };
            // Bind before the checkpoint loader validates the scheduler identity.
            // Native installation runs later and must not introduce a new API.
            const auto fresh = configuration.configure_native_ai;
            configuration.configure_native_ai = [fresh, binding](auto& game) {
                auto configured = fresh(game); if (!configured) return configured;
                return game.galactic_scripts()->ai_scheduler().register_binding("NativeLateFixture", binding);
            };
            const auto prepare = configuration.restore.prepare_galactic;
            configuration.restore.prepare_galactic = [prepare, binding] {
                auto prepared = prepare(); if (!prepared) return prepared;
                auto bound = prepared.value().schedulers.first.register_binding("NativeLateFixture", binding);
                if (!bound) return decltype(prepared)::failure(bound.error());
                return prepared;
            };
        }
    }
    cp::GameSession create(const galactic::GalacticSetup& source) {
        auto game = must(cp::GameSession::create(source)); must(configuration.configure_native_ai(game)); return game;
    }
};
}
void native_provider_isolation_contracts() {
    std::string reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        std::string trace;
        for (const auto fault : {1U, 2U, 3U}) for (const bool throws : {false, true}) for (const bool after : {false, true}) {
            eawr::core::degradation::reset_for_tests();
            NativeIsolationFixture fixture(workers, {fault}, throws, after);
            auto game = fixture.create(fixture.layout); const auto live = fixture.instances.back();
            const auto first = must(game.step(*fixture.executor));
            expect(live->battle_scripts && live->battle_scripts() == &game.galactic_scripts()->ai_scheduler(),
                "battle callback retains the parent scheduler after native phase cleanup, including provider retirement");
            const auto manager = live->view.manager.lock(); expect(bool(manager), "live native isolation manager is retained");
            if (!manager->provider_retired(fault) || manager->lifecycle().retired_providers.size() != 1) {
                std::cerr << "isolation context workers=" << workers << " fault=" << fault << " throws=" << throws << " after=" << after << " retired=";
                for (const auto& [player, reason] : manager->lifecycle().retired_providers) std::cerr << player << ':' << static_cast<unsigned>(reason) << ',';
                std::cerr << " calls="; for (const auto& [player, count] : live->calls) std::cerr << player << ':' << count << ',';
                std::cerr << " lifecycle="; for (const auto& player : manager->lifecycle().players) std::cerr << player.selected.player << ':' << player.initialized << ',';
                std::cerr << '\n';
            }
            expect(manager->provider_retired(fault) && manager->lifecycle().retired_providers.size() == 1,
                "first/middle/last deterministic native fault retires exactly its actual provider");
            // A real native retirement is an error class with actionable context.
            const auto retirement_lines = live->view.retirements ? live->view.retirements->snapshot() : std::vector<std::string>{};
            expect(cp::galactic_ai_provider_retirements(live->view) == 1, "the campaign digest counts the one real retirement");
            expect(retirement_lines.size() == 1 && retirement_lines[0].find("EAWR-GCAI-PROVIDER-0001 [error]") == 0
                && retirement_lines[0].find(" player=" + std::to_string(fault) + " ") != std::string::npos
                && retirement_lines[0].find(" tick=") != std::string::npos && retirement_lines[0].find(" diagnostic=") != std::string::npos,
                "a forced provider retirement logs exactly one ERROR naming player, tick and diagnostic" + (retirement_lines.empty() ? std::string() : ": " + retirement_lines[0]));
            const auto ledger = eawr::core::degradation::snapshot();
            const auto entry = std::find_if(ledger.classes.begin(), ledger.classes.end(), [](const auto& row) {
                return row.code == "EAWR-GCAI-PROVIDER-0001";
            });
            expect(entry != ledger.classes.end() && entry->severity == eawr::core::Severity::error
                && entry->objects == 1 && entry->example_detail.find("player=" + std::to_string(fault)) != std::string::npos
                && entry->example_detail.find("faction=FIXTURE") != std::string::npos
                && entry->example_detail.find("tick=") != std::string::npos
                && entry->example_detail.find("reason=") != std::string::npos
                && entry->example_detail.find("diagnostic=") != std::string::npos,
                "each actual retirement reaches the F3 ledger and summary as one error object with player/faction/tick/cause");
            expect(std::count_if(first.diagnostics.begin(), first.diagnostics.end(), [](const auto& row) {
                return row.code == "EAWR-GCAI-PROVIDER-0001" && row.severity == eawr::core::Severity::error;
            }) == 1, "the completed game tick forwards one retirement error to the viewer diagnostics");
            std::int64_t prior = 100;
            for (const auto& account : game.galaxy().snapshot()->player_economy()->players) {
                const auto expected = account.player == fault ? 100 : 100 + 10 + prior - 100;
                expect(account.credits.raw() / eawr::sim::math::Fixed::scale == expected,
                    "successful sibling reads rolled-back predecessor credits and never duplicates a provisional write");
                prior = expected;
            }
            expect(game.galaxy().native_post_publication_faults() == 0, "unpublished native faults do not count as published-output refusals");
            const auto recording = must(galactic::parse_replay(must(galactic::write_replay(game.record()))));
            auto replayed = fixture.create(recording.setup);
            std::string replay_hash;
            for (std::uint64_t tick = 0; tick < recording.final_tick_count; ++tick) replay_hash = must(replayed.step(*fixture.executor)).state_hash.get();
            expect(replay_hash == game.state_sha256() && must(galactic::write_replay(replayed.record())) == must(galactic::write_replay(game.record()))
                && must(replayed.save_galactic_ai()).state->components == must(game.save_galactic_ai()).state->components,
                "recorded input reconstruction reproduces retirement hashes, native effect journal and canonical provider state");
            const auto saved_ai = must(game.save_galactic_ai());
            const auto ids = ck::game_identities(fixture.layout); const auto bytes = must(ck::save_game_checkpoint(game, ids));
            auto loaded = must(ck::load_game_checkpoint(bytes, ids, fixture.configuration.restore, *fixture.executor));
            expect(must(ck::save_game_checkpoint(loaded.session, ids)) == bytes
                && must(loaded.session.save_galactic_ai()).state->components == saved_ai.state->components, "faulted retirement and every native owner recapture exact checkpoint bytes");
            for (unsigned tick = 0; tick < 3; ++tick)
                expect(must(game.step(*fixture.executor)).state_hash.get() == must(loaded.session.step(*fixture.executor)).state_hash.get(),
                    "faulted checkpoint continues sibling native services with identical hashes");
            trace += first.state_hash.get() + replay_hash;
        }
        for (const bool multiplayer : {false, true}) {
            NativeIsolationFixture fixture(workers, {2U}, false, false);
            fixture.layout.seats[0].kind = galactic::SeatKind::human; fixture.layout.seats[0].human_side_id = 1;
            if (multiplayer) { fixture.layout.seats[2].kind = galactic::SeatKind::human; fixture.layout.seats[2].human_side_id = 2; }
            for (auto& player : fixture.layout.production->players) {
                player.human = std::any_of(fixture.layout.seats.begin(), fixture.layout.seats.end(),
                    [&](const auto& seat) { return seat.player == player.player && seat.kind == galactic::SeatKind::human; });
                player.pay_as_you_go = !player.human;
            }
            auto game = fixture.create(fixture.layout);
            std::size_t native_notices = 0;
            game.set_story_notice_handler([&](const auto&) {
                ++native_notices; return eawr::core::Result<void>::success();
            });
            auto first = must(game.step(*fixture.executor));
            expect(first.story_presentation.size() == 1, "SP and MP host emit one presentation notice for all seats");
            eawr::platform::LiveStoryFeed feed;
            feed.publish(first.story_presentation, [](auto) -> const galactic::story::GoalsState* { return nullptr; });
            const auto delivered = feed.after(0, 1U);
            eawr::viewer::galactic::StoryTextState text;
            expect(delivered.events.size() == 1 && text.apply(delivered.events.front().event)
                && text.lines().size() == 1 && text.lines().front().text_id == "AI player FIXTURE stopped after an internal error",
                "the real story-text HUD model displays the one-line faction notice");
            expect(feed.after(0, 2U).events.size() == 1 && feed.after(0, 3U).events.size() == 1,
                "every seat reads the one notice (WST-135)");
            expect(native_notices == 0, "AI failure notices do not enter native story events or plot inputs");
            const auto second = must(game.step(*fixture.executor));
            expect(second.story_presentation.empty(), "the retirement notice is delivered once, not repeated every frame");
            text.advance(15);
            expect(text.lines().empty(), "the retirement line is transient presentation");
        }
        {
            NativeIsolationFixture fixture(workers, {}, false, false, false, true);
            // The first install takes the runtime prepared from the script as it was; the changed one below is a later install.
            (void)fixture.create(fixture.layout);
            // The host pumps main only at an authored ServiceRate. Raise the
            // fixture's real Lua error during the guaranteed attachment call.
            fixture.setup->modules["Data/Scripts/FreeStore/Late.lua"] =
                "function Base_Definitions() error('hosted AI diagnostic fixture') end\nfunction main() end\n";
            auto game = fixture.create(fixture.layout);
            const auto tick = must(game.step(*fixture.executor));
            const auto error = std::find_if(tick.diagnostics.begin(), tick.diagnostics.end(), [](const auto& row) {
                return row.code == "EAWR-SCRIPT-0211" && row.message.find("hosted AI diagnostic fixture") != std::string::npos;
            });
            expect(error != tick.diagnostics.end() && error->severity == eawr::core::Severity::error
                && error->message.find("faction=FIXTURE") != std::string::npos,
                "ordinary hosted AI script errors reach GameTick with their faction context");
            eawr::core::degradation::reset_for_tests();
            eawr::platform::ScriptFaultLedger ledger;
            ledger.record(tick.diagnostics);
            const auto snapshot = eawr::core::degradation::snapshot();
            expect(std::any_of(snapshot.classes.begin(), snapshot.classes.end(), [](const auto& row) {
                return row.code == "EAWR-SCRIPT-0211" && row.source == "stock" && row.severity == eawr::core::Severity::error;
            }), "the live diagnostic adapter records hosted AI script errors as an ERROR class");
        }
        for (const auto fault : {1U, 2U, 3U}) {
            NativeIsolationFixture late(workers, {fault}, false, true, false, true);
            auto game = late.create(late.layout); const auto live = late.instances.back();
            (void)must(game.step(*late.executor));
            std::cerr << "late isolation context fault=" << fault << " instances=";
            for (const auto id : game.galactic_scripts()->ai_scheduler().instances()) std::cerr << id << ',';
            std::cerr << " calls="; for (const auto& [player, count] : live->calls) std::cerr << player << ':' << count << ',';
            std::cerr << " retired="; for (const auto id : game.galactic_scripts()->ai_scheduler().retired_instances()) std::cerr << id << ',';
            std::cerr << '\n';
            expect(live->view.manager.lock()->provider_retired(fault), "native fault in the after-Lua command tail retires its actual chain owner");
            for (galactic::PlayerId player = 1; player <= 3; ++player) {
                if (player == fault) continue;
                const auto seen = must(game.galactic_scripts()->ai_scheduler().read_global(player, "Seen"));
                expect(seen && std::get<eawr::script::numeric::LuaNumber>(seen->data) == eawr::script::numeric::LuaNumber(1)
                    && live->calls.at(player) == 2, "late native retry reruns native siblings but restores their Lua callbacks to once-only state");
            }
            const auto ids = ck::game_identities(late.layout); const auto bytes = must(ck::save_game_checkpoint(game, ids));
            auto loaded = must(ck::load_game_checkpoint(bytes, ids, late.configuration.restore, *late.executor));
            expect(must(ck::save_game_checkpoint(loaded.session, ids)) == bytes
                && must(game.step(*late.executor)).state_hash.get() == must(loaded.session.step(*late.executor)).state_hash.get(),
                "late native fault checkpoint restores retired ownership and attached Lua continuation exactly");
        }
        {
            eawr::core::degradation::reset_for_tests();
            NativeIsolationFixture staggered(workers, {1, 2}, false, true, false, true, false, true);
            staggered.layout.seats[2].kind = galactic::SeatKind::human; staggered.layout.seats[2].human_side_id = 1;
            staggered.layout.production->players[2].human = true;
            staggered.layout.production->players[2].pay_as_you_go = false;
            auto game = staggered.create(staggered.layout); const auto live = staggered.instances.back();
            auto first = must(game.step(*staggered.executor));
            const auto manager = live->view.manager.lock();
            expect(manager && manager->schedule() == ga::standard_async_schedule,
                "staggered faults use the production fifteen-tick window rather than the reference fixture schedule");
            expect(manager && manager->provider_retired(1) && manager->provider_retired(2) && !manager->provider_retired(3),
                "two command-tail faults retire their actual providers within one completed window");
            expect((*staggered.fault_ticks)[0] > 0 && (*staggered.fault_ticks)[0] < (*staggered.fault_ticks)[1]
                && (*staggered.fault_ticks)[1] <= ga::standard_async_schedule.batch_ticks,
                "the second provider faults on a later virtual tick of the same first window");
            std::cerr << "staggered retirement workers=" << workers << " fault_ticks=" << (*staggered.fault_ticks)[0]
                << ',' << (*staggered.fault_ticks)[1] << " notices=" << first.story_presentation.size() << '\n';
            for (const auto player : {1U, 2U})
                expect(std::count_if(first.diagnostics.begin(), first.diagnostics.end(), [player](const auto& row) {
                    return row.code == "EAWR-GCAI-PROVIDER-0001" && row.severity == eawr::core::Severity::error
                        && row.message.find("player=" + std::to_string(player) + " ") != std::string::npos;
                }) == 1, "both retirements survive discarded attempts as exactly one viewer ERROR each");
            eawr::platform::LiveStoryFeed feed;
            const auto notice_count = first.story_presentation.size();
            feed.publish(first.story_presentation, [](auto) -> const galactic::story::GoalsState* { return nullptr; });
            const auto delivered = feed.after(0, 3U);
            expect(notice_count == 2 && delivered.events.size() == 2
                && std::all_of(delivered.events.begin(), delivered.events.end(), [](const auto& row) {
                    eawr::viewer::galactic::StoryTextState text;
                    return text.apply(row.event) && text.lines().size() == 1
                        && text.lines().front().text_id == "AI player FIXTURE stopped after an internal error";
                }), "the human receives both transient retirement notices from the committed window");
            expect(live->view.retirements->snapshot().size() == 2, "both committed retirements write one process error line");
            const auto ledger = eawr::core::degradation::snapshot();
            expect(std::any_of(ledger.classes.begin(), ledger.classes.end(), [](const auto& row) {
                return row.code == "EAWR-GCAI-PROVIDER-0001" && row.severity == eawr::core::Severity::error && row.objects == 2;
            }), "the committed window publishes both error objects to the degradation ledger");
            const auto ids = ck::game_identities(staggered.layout); const auto bytes = must(ck::save_game_checkpoint(game, ids));
            auto loaded = must(ck::load_game_checkpoint(bytes, ids, staggered.configuration.restore, *staggered.executor));
            expect(must(ck::save_game_checkpoint(loaded.session, ids)) == bytes,
                "staggered retirement checkpoint recaptures canonical bytes without observer state");
            const auto second = must(game.step(*staggered.executor));
            const auto restored = must(loaded.session.step(*staggered.executor));
            expect(second.story_presentation.empty() && restored.story_presentation.empty()
                && second.state_hash.get() == restored.state_hash.get(), "neither live continuation nor restore repeats retirement notices");
            trace += first.state_hash.get() + second.state_hash.get();
        }
        for (const bool throws : {false, true}) {
            NativeIsolationFixture successive(workers, {1, 2}, throws, true);
            auto game = successive.create(successive.layout); const auto live = successive.instances.back();
            (void)must(game.step(*successive.executor));
            const auto manager = live->view.manager.lock();
            expect(manager && manager->provider_retired(1) && manager->provider_retired(2) && !manager->provider_retired(3)
                && live->calls.at(1) == 1 && live->calls.at(2) == 1 && live->calls.at(3) == 1,
                "two successive faults retire in bounded attempts while the third native sibling runs once from the original root");
            NativeIsolationFixture infrastructure(workers, {2}, throws, true, false, false, true);
            eawr::core::degradation::reset_for_tests();
            auto broken = infrastructure.create(infrastructure.layout); const auto infrastructure_attempt = infrastructure.instances.back();
            expect(!broken.step(*infrastructure.executor) && infrastructure_attempt->calls.at(1) == 1
                && infrastructure_attempt->calls.at(2) == 1 && !infrastructure_attempt->calls.contains(3)
                && !infrastructure_attempt->view.manager.lock()->provider_retired(2),
                "executor Result and allocation exception remain infrastructure refusal with no retirement or retry");
            const auto errors = eawr::core::degradation::snapshot();
            expect(std::any_of(errors.classes.begin(), errors.classes.end(), [](const auto& row) {
                return row.code == "EAWR-GCAI-INTERNAL-0001" && row.severity == eawr::core::Severity::error
                    && row.example_detail.find("diagnostic=") != std::string::npos;
            }), "unrecoverable AI Results and exceptions leave an ERROR class even without a provider retirement");
            NativeIsolationFixture published(workers, {2}, throws, true, true);
            auto refused = published.create(published.layout); const auto attempted = published.instances.back();
            const auto failed = refused.step(*published.executor);
            expect(!failed && attempted->calls.at(1) == 1 && attempted->calls.at(2) == 1 && !attempted->calls.contains(3)
                && refused.galaxy().native_post_publication_faults() == 1 && !attempted->view.manager.lock()->provider_retired(2),
                "fault after live output preserves refusal, does not roll back/retire/retry, and does not repeat callbacks");
            if (!throws) {
                NativeIsolationFixture written(workers, {}, false, false, false, false, false, false, true);
                auto written_game = written.create(written.layout); const auto written_attempt = written.instances.back();
                const auto stepped = written_game.step(*written.executor);
                const auto tally = written_attempt->view.apply_tally;
                expect(!stepped && tally && tally->body_live_writes >= 1 && written_game.galaxy().native_post_publication_faults() == 1,
                    "a window body that completes after writing the live world is counted by check_body_world and refused by the publication latch");
            }
        }
        if (reference.empty()) reference = trace; else expect(trace == reference, "whole native provider isolation, checkpoint and input replay equal on 1/2/4/8 workers");
    }
}

// Supporting composition fixture, with explicitly empty gameplay inputs. All
// retained owners are production implementations; this is not opponent proof.
static void switched_battle_difficulty(const cp::GameSession& game) {
    using Level = eawr::sim::tactical::AiLevel;
    using Real = eawr::script::numeric::LuaNumber;
    const auto table = must(eawr::script::foc::AiDifficultyTable::load({
        {"data/xml/ai/players/fixture.xml", "<AIPlayerType><Name>Fixture</Name><Difficulty_Adjustments>"
            "<Hard>Base</Hard></Difficulty_Adjustments></AIPlayerType>"},
        {"data/xml/ai/players/fixture2.xml", "<AIPlayerType><Name>Fixture2</Name><Difficulty_Adjustments>"
            "<Normal>Base</Normal><Hard>Boost</Hard></Difficulty_Adjustments></AIPlayerType>"},
        {"data/xml/difficultyadjustments.xml", R"(<Difficulty_Adjustments><Difficulty_Adjustment Name="Base"/>
            <Difficulty_Adjustment Name="Boost"><Health_Multiplier>2</Health_Multiplier><Shield_Multiplier>3</Shield_Multiplier>
            <Damage_Multiplier>4</Damage_Multiplier><Credit_Multiplier>5</Credit_Multiplier>
            <Space_Build_Time_Multiplier>6</Space_Build_Time_Multiplier></Difficulty_Adjustment></Difficulty_Adjustments>)"}}));
    const cp::GameSession::BattleAiTypes initial{{1, "FIXTURE"}};
    const auto switched = game.battle_ai_type_provider()();
    for (const auto player : {1U, 2U}) {
        const auto hard = cp::campaign_battle_adjustment(table, player, Level::hard, initial, switched);
        expect(hard && hard->health == Real(2) && hard->shield == Real(3) && hard->damage == Real(4)
            && hard->credit == Real(5) && hard->space_build_time == Real(6),
            "a replaced or first controller supplies all five battle multipliers at the session level");
        cp::AutoResolveBattleSide side;
        side.owner = player;
        side.computer = true;
        cp::SpaceEntrySide owner;
        owner.player = player;
        std::vector<std::string> notes;
        cp::populate_space_solver_side({}, {}, owner, nullptr, {}, hard ? &*hard : nullptr, side, notes);
        using FixedValue = eawr::sim::math::Fixed;
        expect(side.difficulty.health == FixedValue::from_integer(2).value()
            && side.difficulty.shield == FixedValue::from_integer(3).value()
            && side.difficulty.damage == FixedValue::from_integer(4).value(),
            "the space solver receives the switched campaign controller's combat scales");
    }
    expect(!cp::campaign_battle_adjustment(table, 2, Level::hard, initial, {}),
        "a side without an initial or switched type has no adjustment");
}

// The synthetic galaxy has no mounted maps. Give its real native AI a space host with two different freestores.
static void switched_battle_checkpoint(cp::GameSession& live, ck::GameLoadOptions options,
    const eawr::sim::PartitionExecutor& executor, std::string& continuation, bool handover = false) {
    namespace tt = eawr::sim::tactical;
    namespace foc = eawr::script::foc;
    using Real = eawr::script::numeric::LuaNumber;
    const auto& layout = live.galaxy().setup();
    const auto identities = ck::game_identities(layout);
    cp::ConflictRecord record;
    record.id = live.galaxy().next_entity_id();
    record.planet = layout.planets.front().id;
    record.invader = 1; record.defender = 2;
    record.tactical.content_identity = layout.content_identity;
    record.tactical.first_free_entity_id = record.id + 3;
    record.tactical.players = {{1, 1, 1, tt::player_flag_commandable}, {2, 2, 2, tt::player_flag_commandable}};
    record.tactical.units = {{record.id + 1, 500, 1}, {record.id + 2, 500, 2}};
    options.content = [](const cp::ConflictRecord&) { return eawr::core::Result<tt::TacticalContent>::success({}); };
    if (handover) {
        record.story_plot = "HANDOVER.XML";
        record.tactical.story.emplace();
    }
    options.configure_session = [content = options.content, handover](cp::GameSession& game) {
        if (handover) {
            namespace st = galactic::story;
            st::Config config; config.factions = {{"A", 1}, {"B", 2}};
            st::SubPlotDef parent; parent.name = "PARENT.XML"; parent.owner = 1; parent.active = true;
            must(game.install_story(config, {{1, parent.name}}, {parent}));
            st::SubPlotDef mission; mission.name = "HANDOVER.XML"; mission.active = true;
            const auto reward = [&](std::string name, std::string kind, std::string faction, std::string value) {
                st::EventDef event; event.name = name; event.type = "STORY_ELAPSED"; event.params[0] = {"0"};
                event.reward_type = kind; event.reward_params[0] = {faction}; event.reward_params[1] = {value};
                mission.events.push_back(std::move(event));
            };
            reward("REMOVE", "SWITCH_CONTROL", "A", "Human");
            reward("REPLACE", "SWITCH_CONTROL", "B", "Fixture");
            reward("FINISH", "VICTORY", "A", "1");
            game.set_story_missions({{mission.name, {mission}}});
        }
        cp::GameSession::ConflictLayerServices layer;
        layer.content = content;
        auto bind = std::make_shared<cp::GameSession::ChildConfigurator>();
        layer.scripts = [ask = game.story_battle_hook_provider(), bind, handover](const cp::ConflictRecord& conflict) {
            const auto hooks = must(ask(conflict));
            const auto type = hooks && hooks->switched_types.contains(1) ? hooks->switched_types.at(1) : "FIXTURE";
            const bool second = handover && conflict.story_plot.empty();
            if (second) {
                expect(type == "HUMAN" && hooks && hooks->switched_types.at(2) == "FIXTURE",
                    "the next battle sees Human and the new AI from the completed mission");
            } else {
                expect(type == "FIXTURE2" && hooks && hooks->switched_types.at(2) == "FIXTURE2",
                    "battle construction sees both the replaced controller and the first campaign profile");
            }
            foc::AiSetup host;
            host.players = {{1, "A", false, !second, second ? "" : type, second},
                {2, "B", false, handover, handover ? hooks->switched_types.at(2) : ""}};
            if (handover && hooks) {
                host.story_plots = hooks->link;
                host.switches_control = hooks->switches_control;
                host.wrap_engine = hooks->wrap;
            }
            foc::AiType ship; ship.name = "SHIP"; ship.type_id = 500;
            host.content.types = {ship};
            host.bounds = foc::AiBounds{-Real(1000), Real(1000), Real(1000), -Real(1000)};
            host.xml = {{"data/xml/gameconstants.xml", "<Root><AI_SpaceEvaluatorRegionSize>1000</AI_SpaceEvaluatorRegionSize></Root>"},
                {"data/xml/ai/players/fixture.xml", "<AIPlayerType><Name>Fixture</Name><SpaceFreeStoreScript>One</SpaceFreeStoreScript></AIPlayerType>"},
                {"data/xml/ai/players/fixture2.xml", "<AIPlayerType><Name>Fixture2</Name><SpaceFreeStoreScript>Two</SpaceFreeStoreScript></AIPlayerType>"}};
            const std::string service = "function Base_Definitions() ServiceRate=0; UnitServiceRate=0 end "
                "function main() while true do pumps=pumps+1; coroutine.yield(true) end end";
            auto prepared = must(foc::prepare_session(host, {
                {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
                {"Data/Scripts/FreeStore/One.lua", "pumps=0; " + service},
                {"Data/Scripts/FreeStore/Two.lua", "pumps=10; " + service}}));
            *bind = std::move(prepared.bind);
            return eawr::core::Result<auth::ScriptScheduler>::success(std::move(prepared.scripts));
        };
        layer.configure = [bind](auth::ScriptedTacticalSession& child) { return (*bind)(child); };
        return game.install_conflict_layer(cp::BattleLayer::space, std::move(layer));
    };
    must(options.configure_session(live));
    if (handover) {
        for (unsigned frame = 0; frame < 3; ++frame) must(live.step(executor));
        for (const auto player : {1U, 2U})
            expect(must((*live.ai_control_switch_slot())(player, "Fixture2")).empty(), "prepare the story sides");
        for (unsigned frame = 0; frame < 3; ++frame) must(live.step(executor));
        record.id = live.galaxy().next_entity_id();
        record.tactical.first_free_entity_id = record.id + 3;
        record.tactical.units = {{record.id + 1, 500, 1}, {record.id + 2, 500, 2}};
    }
    const auto map_save = must(ck::save_game_checkpoint(live, identities));
    auto from_map = must(ck::load_game_checkpoint(map_save, identities, options, executor));
    for (auto* session : {&live, &from_map.session}) {
        must(session->stage_battle(record, must(options.content(record))));
        must(session->step(executor));
        expect(session->battle() != nullptr, "the switched campaign enters a space battle");
    }
    for (unsigned frame = 0; frame < 3; ++frame)
        expect(must(live.step(executor)).state_hash.get() == must(from_map.session.step(executor)).state_hash.get(),
            "a galaxy save before battle keeps the switched controller");
    const auto saved = must(ck::save_game_checkpoint(live, identities));
    auto resumed = must(ck::load_game_checkpoint(saved, identities, options, executor));
    for (unsigned frame = 0; frame < 8; ++frame) {
        const auto expected = must(live.step(executor)).state_hash.get();
        expect(must(resumed.session.step(executor)).state_hash.get() == expected && resumed.session.battle(),
            "a battle saved after the campaign switch continues like uninterrupted play");
        continuation += expected;
    }
    if (!handover) return;
    for (unsigned frame = 0; frame < 60 && live.battle(); ++frame) {
        const auto expected = must(live.step(executor)).state_hash.get();
        expect(must(resumed.session.step(executor)).state_hash.get() == expected, "restored mission returns the same controllers");
        continuation += expected;
    }
    expect(!live.battle() && !resumed.session.battle(), "story victory returned to the campaign");
    const auto after = must(ck::save_game_checkpoint(live, identities));
    auto restored = must(ck::load_game_checkpoint(after, identities, options, executor));
    for (auto* session : {&live, &restored.session}) {
        const auto types = session->battle_ai_type_provider()();
        expect(types.at(1) == "HUMAN" && types.at(2) == "FIXTURE", "campaign save keeps both final controllers");
    }
    for (unsigned frame = 0; frame < 4; ++frame) {
        const auto expected = must(live.step(executor)).state_hash.get();
        expect(must(restored.session.step(executor)).state_hash.get() == expected, "campaign continues equally after handover");
        continuation += expected;
    }
    record.story_plot.clear();
    record.tactical.story.reset();
    record.id = live.galaxy().next_entity_id();
    record.tactical.first_free_entity_id = record.id + 3;
    record.tactical.units = {{record.id + 1, 500, 1}, {record.id + 2, 500, 2}};
    for (auto* session : {&live, &restored.session}) must(session->stage_battle(record, must(options.content(record))));
    for (unsigned frame = 0; frame < 4; ++frame) {
        const auto expected = must(live.step(executor)).state_hash.get();
        expect(must(restored.session.step(executor)).state_hash.get() == expected && restored.session.battle(),
            "the same sides enter and continue their second battle after reload");
        continuation += expected;
    }
}

void real_factory_contracts(bool configured_cadence, bool invalid_freestore, bool broken_library, int freestore_fault) {
    std::string baseline, switch_baseline, broken_library_baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        auto executor = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
        auto layout = galactic::synthetic_galaxy({.seed = 42, .planets = 2, .players = 2, .fleets_per_player = 0});
        layout.player_economy = galactic::PlayerEconomySetup{{{1, eawr::sim::math::Fixed::from_raw(100 * eawr::sim::math::Fixed::scale),
            eawr::sim::math::Fixed::from_raw(1000 * eawr::sim::math::Fixed::scale), 1, 5},
            {2, {}, eawr::sim::math::Fixed::from_raw(1000 * eawr::sim::math::Fixed::scale), 1, 5}}};
        // EAWR-SIM-0501 fleet control requires graph rules; this empty composition has no routes,
        // so it authors the same named zero-distance graph seam as the other empty provider fixtures.
        layout.rules.maximum_fleet_movement_distance = eawr::sim::math::Fixed{};
        layout.fleet_control = galactic::FleetControlSetup{};
        layout.rules.fiscal_cycle_frames = 18000;
        layout.fiscal = galactic::FiscalSetup{eawr::sim::math::Fixed::from_raw(1000 * eawr::sim::math::Fixed::scale), {}, {}};
        layout.production = galactic::ProductionSetup{};
        layout.production->maximum_human_queue = 1;
        for (const auto& player : layout.players) {
            layout.fiscal->players.push_back({player.player_id, false, eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale)});
            galactic::ProductionPlayer builder; builder.player = player.player_id; builder.human = builder.uses_population_cap = true;
            layout.production->players.push_back(builder);
        }
        for (const auto& planet : layout.planets) {
            layout.fiscal->planets.push_back({planet.id, {}});
            galactic::PlanetProduction location; location.planet = planet.id; location.target_owner = planet.owner;
            layout.production->planets.push_back(location);
        }
        auto setup = std::make_shared<cp::GalacticAiRuntimeSetup>(); setup->executor = executor;
        const ga::ServicePeriods configured_periods{300, 3, 10, 10, 300, 5};
        if (configured_cadence) setup->lifecycle.service_periods = configured_periods;
        auto content = std::make_shared<eawr::script::foc::ai::GalacticSelectionContent>(); setup->content = content;
        setup->immediate_instances = setup->immediate_requests = 16; setup->content_identity = std::string(64, 'a');
        setup->perception.seed = 42; setup->perception.players = {{1, 1, "A", "NORMAL", false, true, false, 0}, {2, 2, "B", "NORMAL", false, false, false, 0}};
        setup->perception.enemy_relations = std::vector<galactic::NestedCreationRelation>{{1, 1, false}, {1, 2, true},
            {2, 1, true}, {2, 2, false}};
        for (const auto& planet : layout.planets) setup->perception.planets.push_back({planet.id, "P" + std::to_string(planet.id), planet.id, {}, {}, {}, {}, {}});
        setup->perception.cache_intervals.emplace("ENEMYFORCE.SPACETOTALUNNORMALIZED", eawr::script::foc::ai::real(0));
        eawr::script::foc::AiType budget_type; budget_type.type_id = 500; budget_type.name = "BUDGET_TYPE";
        setup->perception.types.push_back(budget_type);
        eawr::script::foc::ai::GalacticEconomyType budget_economy; budget_economy.type = 500;
        budget_economy.generic_price = eawr::script::foc::ai::real(100); budget_economy.generic_seconds = eawr::script::foc::ai::real(2);
        setup->perception.economy_types.push_back(budget_economy);
        setup->lifecycle.players = {{1, "FIXTURE", "NORMAL", 2, {}}};
        setup->lifecycle.categories = {{"OFFENSIVE", 1}};
        setup->lifecycle.xml = {
            {"data/xml/ai/players/fixture.xml", R"(<AIPlayerType><Name>Fixture</Name><Templates><Galactic>Default</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)"},
            {"data/xml/ai/players/fixture2.xml", R"(<AIPlayerType><Name>Fixture2</Name><Templates><Galactic>Other</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)"},
            {"data/xml/ai/templates/fixture.xml", R"(<AITemplates><Default><Budget><Offensive>One</Offensive></Budget></Default><Other><Budget><Offensive>One</Offensive></Budget></Other></AITemplates>)"},
            {"data/xml/ai/perceptualequations/fixture.xml", R"(<Equations><One>1</One><Timeline>Game.Timeline</Timeline><Budget>Variable_Self.BudgetFractionToBuild {Parameter_Type="BUDGET_TYPE"}</Budget><Category>Variable_Self.BudgetFractionToBuild {Parameter_Type="BUDGET_TYPE",Parameter_Category=1}</Category></Equations>)"},
            {"data/xml/difficultyadjustments.xml", R"(<Difficulty_Adjustments><Difficulty_Adjustment Name="Normal"/></Difficulty_Adjustments>)"}
        };
        for (const auto& [path, text] : setup->lifecycle.xml) { static_cast<void>(text); setup->lifecycle.xml_paths.push_back(path); }
        setup->modules = {{"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={} FriendlyContrastTypes={} end"}};
        if (broken_library) {
            // Owner rule 2026-12-08: a contrast library that cannot load is reported and left unloaded; retail goes on without it.
            setup->modules["Data/Scripts/Library/PGAICommands.lua"] = "this is invalid lua !";
        }
        if (invalid_freestore) {
            setup->lifecycle.xml["data/xml/ai/players/fixture.xml"] = R"(<AIPlayerType><Name>Fixture</Name><GalacticFreeStoreScript>Broken</GalacticFreeStoreScript><Templates><Galactic>Default</Galactic></Templates><Difficulty_Adjustments><Normal>Normal</Normal></Difficulty_Adjustments></AIPlayerType>)";
            // 0: a required child with a syntax error. 1 (audit S1): a failing root chunk. 2 (audit S1): the named file is not mounted.
            // Each leaves player 1 without a freestore and the campaign goes on.
            if (freestore_fault == 0) {
                setup->modules.emplace("Data/Scripts/FreeStore/Broken.lua", "require('BrokenChild')");
                setup->modules.emplace("Data/Scripts/FreeStore/BrokenChild.lua", "T = { A = {nil, true}\n B = {nil, false} }");
            } else if (freestore_fault == 1) {
                setup->modules.emplace("Data/Scripts/FreeStore/Broken.lua", "error('freestore root chunk fails')");
            }
        }
        cp::GalacticAiRuntimeProviders providers;
        providers.execution_input = [](auto player, const auto&, const auto&, const auto&, const auto*) {
            ga::ExecutionRouteInput input; input.player = player;
            return eawr::core::Result<ga::ExecutionRouteInput>::success(std::move(input));
        };
        // Explicit supporting fixture: it authors no plans/build heads. Stock
        // production remains incomplete until R1's actual publisher is bound.
        providers.build_budgets = [rows = std::make_shared<const std::vector<eawr::script::foc::ai::GalacticBudgetBuild>>()]
            (const auto&, const auto& actions, const auto&) {
            expect(actions.purchases().empty(), "empty-head fixture has no native build purchases");
            return eawr::core::Result<cp::GalacticAiRuntimeProviders::BuildBudgetPublication>::success(rows);
        };
        providers.initialize_freestore = [](auto player, auto& actions, const auto&, const auto&) {
            return actions.qualified_freestore().initialize(player, {});
        };
        providers.freestore_types = {{1, ga::FreestoreKind::unit, false}};
        providers.prepare_connectivity = [](const auto&, auto&, auto&, const auto&) {
            return eawr::core::Result<eawr::script::foc::ai::GalacticConnectivity>::success({});
        };
        providers.bind_actions = [](auto&, auto&, auto&, auto, auto, auto) { return eawr::core::Result<void>::success(); };
        providers.prepare_child_scripts = [](auto, auto, auto) {
            cp::GalacticAiRuntimeProviders::ChildScripts pair;
            pair.parent_queries = [](const auto&) { return cp::GalacticParentQuery{}; };
            return eawr::core::Result<cp::GalacticAiRuntimeProviders::ChildScripts>::success(std::move(pair));
        };
        using BattleKind = cp::GalacticAiBattleKind;
        std::vector<BattleKind> notices;
        bool staging = false;
        providers.prepare_battle = [&notices, &staging](auto, auto, auto) {
            return cp::GalacticAiRuntimeProviders::BattleListener([&notices, &staging](const auto& facts) {
                expect(staging && facts.conflict.invader == 1 && facts.conflict.defender == 2 && !facts.auto_resolve,
                    "only the staged controller battles notify the fixture");
                notices.push_back(facts.kind);
                return eawr::core::Result<void>::success();
            });
        };
        providers.placement = [](const auto&, const auto&, auto) -> eawr::core::Result<galactic::GalacticSession::NativeForcePlacement> {
            throw std::runtime_error("fixture must not fabricate placement");
        };
        providers.shadow_placement = [](const auto&, const auto&, auto) -> eawr::core::Result<galactic::GalacticSession::NativeForcePlacement> {
            throw std::runtime_error("fixture must not fabricate shadow placement");
        };
        auto configuration = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
        bool refuse_outer_scheduler{};
        auth::ScriptScheduler* refusal_scripts{};
        std::vector<std::shared_ptr<unsigned>> route_reads;
        std::vector<std::shared_ptr<eawr::script::foc::ai::GalacticWorld>> worlds;
        std::vector<std::shared_ptr<eawr::script::foc::ai::Engine>> engines;
        std::vector<std::shared_ptr<ExternalFixture>> external;
        std::vector<std::shared_ptr<ExternalFixture>> tails;
        std::vector<std::weak_ptr<const cp::ComposedGalacticAiState>> states;
        std::vector<std::weak_ptr<const ga::Manager>> managers;
        struct CopiedInput { std::uint8_t value{}; bool fail_once{}; };
        std::vector<std::shared_ptr<CopiedInput>> copied_inputs;
        unsigned births{};
        must(cp::configure_galactic_ai_runtime(*configuration, setup, [providers, &route_reads, &worlds, &engines, &external, &tails, &states, &managers, &copied_inputs, &births,
            &refuse_outer_scheduler, &refusal_scripts, instance_bound = setup->immediate_instances] {
            auto fresh = providers;
            fresh.prepare_fresh_freestore = [&births](auto& actions, const auto&, const auto&) {
                must(actions.capture()); ++births;
                return eawr::core::Result<void>::success();
            };
            external.push_back(std::make_shared<ExternalFixture>());
            fresh.external.emplace("TEST_EXTERNAL", external.back());
            tails.push_back(std::make_shared<ExternalFixture>("TEST_Z_EXTERNAL"));
            fresh.external.emplace("TEST_Z_EXTERNAL", tails.back());
            copied_inputs.push_back(std::make_shared<CopiedInput>());
            // This supporting world has no gameplay actors. Publish its actual
            // initialized empty owner while exercising derived-copy rollback.
            fresh.publish_freestore = [derived = copied_inputs.back(), source = external.back()](const auto& actions, auto& input, const auto&, const auto& executor) {
                must(actions.capture()); // The final production owner is readable.
                input.pool = must(actions.qualified_freestore().publish(executor));
                derived->value = source->value;
                if (derived->fail_once) {
                    derived->fail_once = false;
                    eawr::core::Diagnostic error; error.code = "TEST-DERIVED-PUBLICATION";
                    error.message = "derived input publication refuses after its partial copy";
                    return eawr::core::Result<void>::failure(std::move(error));
                }
                return eawr::core::Result<void>::success();
            };
            fresh.observe = [&states, &managers](const auto& view) { states.push_back(view.state); managers.push_back(view.manager); };
            auto reads = std::make_shared<unsigned>();
            fresh.bind_actions = [&worlds, &engines, &route_reads, &refuse_outer_scheduler, &refusal_scripts, reads](auto& parent, auto&, auto&, auto engine, auto world, auto) {
                if (refuse_outer_scheduler) refusal_scripts = &parent.galactic_scripts()->ai_scheduler();
                worlds.push_back(std::move(world)); engines.push_back(std::move(engine)); route_reads.push_back(reads);
                return eawr::core::Result<void>::success();
            };
            fresh.execution_input = [reads](auto player, const auto& snapshot, const auto& world, const auto& engine, const auto* reconstruction) {
                ga::ExecutionRouteInput input; input.player = player; input.maximum_distance = eawr::script::foc::ai::real(++*reads == 1 ? 125 : 1);
                const auto equation = must(eawr::script::foc::ai::parse_equation("FIXTURE_RAW_SPACE",
                    "Variable_Target.EnemyForce.SpaceTotalUnnormalized", {}));
                const auto before = must(world.state_hash());
                eawr::script::foc::ai::AiRandom random;
                for (const auto& planet : snapshot.planets()) {
                    const auto* target = engine.target_of_object(planet.id);
                    expect(target != nullptr, "real execution reconstruction has retained targets");
                    const eawr::script::foc::ai::Context context{player, 2, {}, target};
                    const auto power = reconstruction ? world.reconstruction_enemy_space(*reconstruction, context)
                        : world.perception(engine, equation, context, random);
                    expect(power.has_value(), "qualified raw enemy-space getter resolves in real empty-force fixture");
                    input.planets.push_back({planet.id, planet.position, {}, *power, {}, true});
                }
                if (reconstruction) expect(must(world.state_hash()) == before,
                    "derived restore reads archived or absent raw rows without native cache/visibility writes");
                if (*reads > 1) std::reverse(input.planets.begin(), input.planets.end());
                return eawr::core::Result<ga::ExecutionRouteInput>::success(std::move(input));
            };
            if (refuse_outer_scheduler) {
                struct RefusedImmediateHost final : auth::ImmediateEffectHost {
                    static eawr::core::Diagnostic refusal() {
                        eawr::core::Diagnostic error; error.code = "TEST-S6-OUTER-CAPTURE";
                        error.message = "S6 fixture outer capture refused"; return error;
                    }
                    eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>> capture() const override {
                        return eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>>::failure(refusal());
                    }
                    eawr::core::Result<void> publish(std::unique_ptr<auth::ImmediateEffectState>) override {
                        return eawr::core::Result<void>::failure(refusal());
                    }
                };
                fresh.initialize_freestore = [initialize = providers.initialize_freestore, &refusal_scripts, instance_bound]
                    (auto player, auto& actions, const auto& snapshot, const auto& admitted) {
                    if (auto initialized = initialize(player, actions, snapshot, admitted); !initialized) return initialized;
                    if (!refusal_scripts) throw std::runtime_error("refusal fixture requires its borrowed scheduler");
                    expect(refusal_scripts->instances().empty(), "empty-owner fixture pumps no player Lua before the outer service");
                    // Replace the host after Manager's normal bind. With no
                    // instances, its first capture is the bridge's outer service.
                    return refusal_scripts->set_immediate_effect_host(std::make_shared<RefusedImmediateHost>(), instance_bound);
                };
            }
            return eawr::core::Result<cp::GalacticAiRuntimeProviders>::success(std::move(fresh));
        }));
        if (broken_library) {
            expect(std::any_of(setup->load_diagnostics.begin(), setup->load_diagnostics.end(), [](const auto& note) {
                return note.find("galactic AI contrast library: AI contrast definitions not loaded: EAWR-SCRIPT-") != std::string::npos;
            }), "a contrast library that cannot load is reported with its EAWR-SCRIPT code and does not stop the campaign start");
        }
        expect(external.size() == 1, "the configuration check prepares one provider set");
        auto game = must(cp::GameSession::create(layout)); must(configuration->configure_native_ai(game));
        expect(external.size() == 1 && worlds.size() == 1, "the first fresh install takes the runtime the configuration check prepared");
        const auto game_manager = managers.back(); // this session's lifecycle owner (later restores create their own)
        expect(births == 1, "fresh actor facts are prepared exactly once at live birth");
        expect(worlds.back()->evaluate_read_only(*engines.back(), "Timeline", 1, nullptr) == eawr::script::foc::ai::real(0),
            "fresh runtime publishes explicit global constructor timeline before manager initialization");
        const auto before_manager = must(game.save_galactic_ai());
        {
            const auto manager = std::const_pointer_cast<ga::Manager>(game_manager.lock());
            must(manager->replace_player_type(1, "Fixture2"));
            expect(must(manager->record_sync_hash()) == must(manager->record_sync_hash(true)),
                "replacing an AI player type refreshes that player's retained synchronization record");
            must(game.restore_galactic_ai(before_manager));
        }
        auto uninitialized = before_manager;
        auto constructor = must(ga::decode_funding_state(uninitialized.state->components.at("funding")));
        expect(constructor.empty(), "pre-manager funding snapshot has no initialized ledger");
        constructor.timeline = 3;
        uninitialized.state->components.at("funding") = must(ga::encode_funding_state(constructor));
        must(game.restore_galactic_ai(uninitialized));
        expect(worlds.back()->evaluate_read_only(*engines.back(), "Timeline", 1, nullptr) == eawr::script::foc::ai::real(0),
            "funding restore cannot replace the actual unserviced mode timeline");
        must(game.restore_galactic_ai(before_manager));
        for (unsigned frame = 0; frame < 3; ++frame) must(game.step(*executor));
        if (broken_library) {
            // The campaign runs on, saves and loads: a restore of the saved game takes the same decision and the same continuation.
            const auto identities = ck::game_identities(layout);
            const auto saved = must(ck::save_game_checkpoint(game, identities));
            auto restored = must(ck::load_game_checkpoint(saved, identities, configuration->restore, *executor));
            std::string continuation;
            for (unsigned frame = 0; frame < 30; ++frame) {
                const auto expected = must(game.step(*executor)).state_hash.get();
                expect(must(restored.session.step(*executor)).state_hash.get() == expected,
                    "a campaign saved and loaded without its contrast library continues identically");
                continuation += expected;
            }
            if (broken_library_baseline.empty()) broken_library_baseline = continuation;
            else expect(broken_library_baseline == continuation, "broken contrast library continuation equals on 1/2/4/8 workers");
            continue;
        }
        if (invalid_freestore) {
            expect(std::any_of(setup->load_diagnostics.begin(), setup->load_diagnostics.end(), [](const auto& note) {
                return note.find("galactic freestore disabled for player 1") != std::string::npos;
            }), "invalid required freestore module produces a player-specific load note");
            const auto identities = ck::game_identities(layout);
            const auto saved = must(ck::save_game_checkpoint(game, identities));
            auto restored = must(ck::load_game_checkpoint(saved, identities, configuration->restore, *executor));
            std::string continuation;
            for (unsigned frame = 0; frame < 30; ++frame) {
                const auto expected = must(game.step(*executor)).state_hash.get();
                expect(must(restored.session.step(*executor)).state_hash.get() == expected,
                    "disabled freestore remains disabled after checkpoint restore");
                continuation += expected;
            }
            if (baseline.empty()) baseline = continuation;
            else expect(baseline == continuation, "invalid freestore continuation equals on 1/2/4/8 workers");
            continue;
        }
        const auto ordinary_budget = must(game.save_galactic_ai());
        auto revised_budget = ordinary_budget;
        auto funding = must(ga::decode_funding_state(revised_budget.state->components.at("funding")));
        funding.timeline = 4;
        funding.at(1).last_service_income = eawr::sim::math::Fixed::from_raw(50 * eawr::sim::math::Fixed::scale);
        funding.at(1).categories.at(1).income = eawr::sim::math::Fixed::from_raw(10 * eawr::sim::math::Fixed::scale);
        funding.at(1).categories.at(1).cash = eawr::sim::math::Fixed::from_raw(25 * eawr::sim::math::Fixed::scale);
        revised_budget.state->components.at("funding") = must(ga::encode_funding_state(funding));
        must(game.restore_galactic_ai(revised_budget));
        const auto budget_native = must(game.save_galactic_ai());
        expect(worlds.back()->evaluate_read_only(*engines.back(), "Timeline", 1, nullptr) == eawr::script::foc::ai::real(1)
            && worlds.back()->evaluate_read_only(*engines.back(), "Budget", 1, nullptr) == eawr::script::foc::ai::parse_real("0.5").value()
            && worlds.back()->evaluate_read_only(*engines.back(), "Category", 1, nullptr) == eawr::script::foc::ai::real(100) / eawr::script::foc::ai::real(45),
            "restored budgets consume decoded funding while Timeline reads the serviced mode owner");
        expect(must(game.save_galactic_ai()).state->components == budget_native.state->components,
            "read-only economy publication and nested getters leave native state unchanged");
        must(game.restore_galactic_ai(ordinary_budget));
        auto expired = worlds.back()->state();
        expect(expired.cache.size() == layout.planets.size() && std::all_of(expired.cache.begin(), expired.cache.end(), [&](const auto& row) {
            return row.interval == eawr::script::foc::ai::real(0) && row.frame < worlds.back()->synchronized_frame();
        }), "serviced fixture saves expired raw enemy-space caches before the execution deadline");
        expired.cache.pop_back(); must(worlds.back()->restore(expired));
        expect(worlds.back()->state().cache.size() == 1,
            "saved perception has an expired archived row and a missing row requiring an unpublished getter");
        const auto captured = must(game.save_galactic_ai());
        expect(captured.state && captured.state->components.size() == 9, "serviced runtime captures six real native owners, the galactic-async lane and two qualified external fixtures");
        const auto composed = states.back().lock(); expect(static_cast<bool>(composed), "real composed state is retained");
        const auto warm_hash = must(composed->state_hash());
        external.back()->set(2); tails.back()->refuse_capture();
        expect(!composed->state_hash(), "later external capture refusal follows changed payload without stale digest success");
        const auto live_hash = must(composed->state_hash());
        const auto live_capture = must(game.save_galactic_ai());
        expect(live_hash != warm_hash && live_capture.state->components.at("TEST_EXTERNAL") == std::vector<std::uint8_t>{2}
            && live_hash == must(ga::native_state_hash(*live_capture.state)), "live external epoch mutation and refusal retry match independently captured full oracle");
        external.back()->set(1);
        expect(must(composed->state_hash()) == warm_hash, "owned external setter restores original hash without composed restore invalidation");
        auto changed = captured; changed.state->components.at("TEST_EXTERNAL").front() = 2;
        const auto original_hash = game.state_sha256();
        external.back()->fail_once = true;
        expect(!game.restore_galactic_ai(changed) && external.back()->value == 1 && game.state_sha256() == original_hash,
            "external partial failure rolls all native owners back with identical digest");
        copied_inputs.back()->fail_once = true;
        expect(!game.restore_galactic_ai(changed) && external.back()->value == 1 && copied_inputs.back()->value == 1
            && game.state_sha256() == original_hash
            && must(game.save_galactic_ai()).state->components == captured.state->components,
            "partial derived publication refusal rolls every native owner back and republishes previous input");
        must(game.restore_galactic_ai(changed));
        expect(external.back()->value == 2 && copied_inputs.back()->value == 2 && game.state_sha256() != original_hash,
            "successful publication observes restored external state after final production owner");
        {   // The external owners (the async outbox) restore before the goals and the world: goal validation asks the outbox
            // whether a lane-decided invasion is still pending, and a save made while one is pending must load.
            auto emptied = worlds.back()->state(); const auto saved_rows = emptied.cache.size(); emptied.cache.clear();
            must(worlds.back()->restore(emptied));
            std::size_t seen_rows = saved_rows + 1; bool observed = false;
            external.back()->on_restore = [&] { observed = true; seen_rows = worlds.back()->state().cache.size(); };
            must(game.restore_galactic_ai(captured));
            external.back()->on_restore = nullptr;
            expect(observed && seen_rows == 0 && worlds.back()->state().cache.size() == saved_rows,
                "external native owners restore before the perception and goal owners");
        }
        expect(game.state_sha256() == original_hash, "external restoration reproduces canonical native hash");
        ga::ExecutionStateContributor execution_codec([&](const ga::ExecutionRetainedState& state) {
            const auto snapshot = game.galaxy().snapshot();
            const auto invalid = [] {
                eawr::core::Diagnostic error; error.code = "TEST-EXECUTION-REFERENCE";
                error.message = "execution inspection names an unresolved reconstructed native reference";
                return eawr::core::Result<void>::failure(std::move(error));
            };
            for (const auto& [player, row] : state) {
                if (std::none_of(snapshot->players().begin(), snapshot->players().end(),
                    [player](const auto& who) { return who.player_id == player; })) return invalid();
                for (const auto node : row.node_order)
                    if (std::none_of(snapshot->planets().begin(), snapshot->planets().end(),
                        [node](const auto& planet) { return planet.id == node; })) return invalid();
                for (const auto& [object, plan] : row.reservations)
                    if (!engines.back()->galactic_reservation_valid(player, object, plan)) return invalid();
            }
            return eawr::core::Result<void>::success();
        });
        must(execution_codec.restore(*captured.state));
        const auto route_state = execution_codec.state().at(1);
        expect(route_state.initialized && route_state.finder_present && route_state.node_order.size() == layout.planets.size()
            && route_state.maximum_distance == eawr::script::foc::ai::real(125), "factory retains initialized nodes and movement maximum across refresh inputs");
        const auto route_work = worlds.back()->work();
        const auto first_planet = layout.planets.front().id;
        expect(!worlds.back()->publish_execution_routes(true, 999, {{1, first_planet, 999999, true, {}, {}, {}}})
            && worlds.back()->execution_route(1, first_planet, first_planet)
            && worlds.back()->work().prepared_objects == route_work.prepared_objects,
            "unresolved route publication refuses atomically without recopying completed objects");
        const auto identities = ck::game_identities(layout); const auto saved = must(ck::save_game_checkpoint(game, identities));
        if (configured_cadence) setup->lifecycle.service_periods = ga::retail_service_periods;
        auto restored = must(ck::load_game_checkpoint(saved, identities, configuration->restore, *executor));
        if (configured_cadence) {
            expect(must(ck::parse_checkpoint(saved)).find(ck::SectionId::galactic_owner) && restored.work.resimulated_ticks == 0,
                "configured AI periods restore through direct owners without replaying ticks");
            expect(managers.front().lock()->service_periods() == configured_periods
                && managers.back().lock()->service_periods() == configured_periods,
                "native lifecycle section imports saved periods despite fresh retail defaults");
        }
        expect(must(ck::save_game_checkpoint(restored.session, identities)) == saved, "factory restore canonically recaptures serviced native state");
        expect(births == 1, "checkpoint reconstruction and native rollback never apply fresh actor defaults");
        const auto reads_after_restore = *route_reads.back();
        std::string continuation;
        for (unsigned frame = 0; frame < 5; ++frame) {
            const auto expected = must(game.step(*executor)).state_hash.get();
            expect(must(restored.session.step(*executor)).state_hash.get() == expected, "real runtime first resumed deadlines/accounts/RNG equal control");
            continuation += expected;
        }
        expect(*route_reads.back() == reads_after_restore, "resumed execution does not refresh routes before the saved deadline");
        const auto reads_before_deadline = *route_reads.front();
        bool refreshed{};
        for (std::uint64_t frame = 0; frame <= route_state.next_refresh + 100; ++frame) {
            const auto expected = must(game.step(*executor)).state_hash.get();
            expect(must(restored.session.step(*executor)).state_hash.get() == expected,
                "expired-cache restored continuation equals control through first admitted execution deadline");
            continuation += expected;
            if (*route_reads.front() != reads_before_deadline) {
                expect(*route_reads.back() == reads_after_restore + 1,
                    "control and restored owners refresh once on the same first admitted deadline");
                const auto live = worlds.back()->state();
                expect(std::all_of(live.cache.begin(), live.cache.end(), [&](const auto& row) {
                    return row.frame > expired.cache.front().frame;
                }), "first normal execution admission refreshes expired caches after read-only reconstruction");
                refreshed = true; break;
            }
        }
        expect(refreshed, "continuation reaches a real saved execution deadline");
        if (configured_cadence) for (unsigned frame = 0; frame < 90; ++frame) {
            const auto expected = must(game.step(*executor)).state_hash.get();
            expect(must(restored.session.step(*executor)).state_hash.get() == expected,
                "non-default direct restore matches 90 further serviced ticks");
            continuation += expected;
        }
        if (baseline.empty()) baseline = continuation; else expect(baseline == continuation, "real serviced runtime equals on 1/2/4/8");
        if (!configured_cadence) {
            // #6917: the control-switch story reward reaches the AI through the slot the runtime binds at install.
            const auto slot = game.ai_control_switch_slot();
            expect(slot && static_cast<bool>(*slot), "an installed native AI binds the control-switch slot");
            const auto manager = game_manager.lock();
            expect(manager && manager->player_type(1) == "FIXTURE", "the fixture player starts as its authored type");
            const auto refused_type = must((*slot)(1, "Missing_Type"));
            const auto refused_player = must((*slot)(3, "Fixture2"));
            expect(refused_type.find("not defined") != std::string::npos && refused_player.find("no native AI instance") != std::string::npos
                && manager->player_type(1) == "FIXTURE", "an undefined type or unknown player is refused by name and changes nothing");
            expect(must((*slot)(2, "Fixture2")).empty(), "a campaign switch supplies a first battle profile");
            const auto profiles = must(game.story_battle_hooks({}));
            expect(profiles && profiles->switched_types.at(2) == "FIXTURE2" && manager->player_type(2).empty(),
                "WGS-136: the battle sees the first profile without adding a galactic service");
            expect(must((*slot)(1, "fixture")).empty(), "the same type is accepted and its instance is reused");
            for (unsigned frame = 0; frame < 3; ++frame) must(game.step(*executor));
            expect(manager->player_type(1) == "FIXTURE", "naming the current type changes no AI state");
            const auto accepted = must((*slot)(1, "Fixture2"));
            expect(accepted.empty(), "a defined type is accepted (the slot answered: " + accepted + ")");
            for (unsigned frame = 0; frame < 3; ++frame) must(game.step(*executor));
            expect(manager->player_type(1) == "FIXTURE2" && manager->lifecycle().players.front().initialized,
                "the player plays as the new type after the switch and its fresh instance has been initialized");
            const auto switched_identities = ck::game_identities(layout);
            const auto switched_saved = must(ck::save_game_checkpoint(game, switched_identities));
            auto switched = must(ck::load_game_checkpoint(switched_saved, switched_identities, configuration->restore, *executor));
            expect(managers.back().lock()->player_type(1) == "FIXTURE2", "a save after the switch restores the new type");
            switched_battle_difficulty(switched.session);
            const auto restored_profiles = must(switched.session.story_battle_hooks({}));
            expect(restored_profiles && restored_profiles->switched_types.at(2) == "FIXTURE2",
                "WGS-136: a restored campaign supplies the same new battle profile");
            for (unsigned frame = 0; frame < 20; ++frame) {
                const auto expected = must(game.step(*executor)).state_hash.get();
                expect(must(switched.session.step(*executor)).state_hash.get() == expected, "the switched player continues equal to its restored copy");
                continuation += expected;
            }
            {   // The slot is a runtime callback, not saved state: a restored session binds its own, and a later switch works in it.
                const auto restored_slot = switched.session.ai_control_switch_slot();
                expect(restored_slot && static_cast<bool>(*restored_slot), "a restored session binds the control-switch slot again at install");
                expect(must((*restored_slot)(1, "Fixture")).empty(), "a restored session accepts a further switch");
                for (unsigned frame = 0; frame < 3; ++frame) must(switched.session.step(*executor));
                expect(managers.back().lock()->player_type(1) == "FIXTURE", "and applies it to its own restored AI state");
            }
            switched_battle_difficulty(game);
            expect(notices.empty(), "no battle notifications before the staged battles");
            staging = true;
            switched_battle_checkpoint(game, configuration->restore, *executor, continuation);
            constexpr auto entered = BattleKind::entered, returned = BattleKind::returned;
            expect(notices == std::vector{entered, entered},
                "live and map reload each enter once, the in-battle reload does not enter again");
            notices.clear();
            auto mission = must(cp::GameSession::create(layout));
            must(configuration->configure_native_ai(mission));
            const auto mission_manager = managers.back();
            switched_battle_checkpoint(mission, configuration->restore, *executor, continuation, true);
            staging = false;
            expect(notices == std::vector{entered, entered, returned, returned, entered, entered},
                "two mission entries, returns for live and in-battle reload, then two entries after the handover");
            expect(mission_manager.lock()->player_stood_down(1), "Human stops the campaign AI at the next service");
            if (switch_baseline.empty()) switch_baseline = continuation; else expect(switch_baseline == continuation, "a switched player equals on 1/2/4/8 workers");
            refuse_outer_scheduler = true;
            const auto prepared_sets = external.size();
            auto faulted = must(cp::GameSession::create(layout)); must(configuration->configure_native_ai(faulted));
            expect(external.size() == prepared_sets + 1 && worlds.back() != worlds.front(), "every later fresh install prepares its own runtime");
            const auto refused = faulted.step(*executor);
            expect(!refused && refused.error().message.find("S6 fixture outer capture refused") != std::string::npos,
                "outer scheduler refuses after the runtime before_service hook completed");
            refuse_outer_scheduler = false;
            auto independent = must(galactic::GalacticSession::create(layout));
            const std::vector<galactic::PlayerId> players{1};
            auto opened = independent.begin_native_barrier(players, 1);
            expect(opened && opened.value(), "a refused outer scheduler releases its barrier before the failed game is destroyed");
            if (opened && opened.value()) {
                must(opened.value()->begin_tail()); must(opened.value()->commit());
            }
            {
            // Exercise the real live-preparation binding after it has created both the plot and resident scoring instances.
            const auto directory = std::filesystem::temp_directory_path() / ("eawr-scoring-bound-" + std::to_string(workers));
            std::filesystem::remove_all(directory);
            const auto write = [&](const std::filesystem::path& path, const std::string& value) {
                std::filesystem::create_directories(path.parent_path());
                std::ofstream out(path, std::ios::binary); out << value;
            };
            write(directory / "xml" / "gameconstants.xml",
                "<GameConstants><Game_Scoring_Script_Name>BoundScoring</Game_Scoring_Script_Name></GameConstants>");
            write(directory / "scripts" / "miscellaneous" / "BoundScoring.lua",
                "function Base_Definitions() ServiceRate=0 end\nfunction main() while true do coroutine.yield(true) end end\n");
            write(directory / "scripts" / "story" / "BoundPlot.lua",
                "function Base_Definitions() end\nfunction main() end\nfunction unused() Spawn_Unit() end\n");
            eawr::vfs::MountSpec mount; mount.layer_id = "scoring-bound-live"; mount.data_root = directory;
            const auto files = must(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
            namespace st = eawr::sim::galactic::story;
            st::SubPlotDef plot; plot.name = "Bound.xml"; plot.owner = 1; plot.script = "BoundPlot";
            const std::vector<st::SubPlotDef> plots{plot};
            setup->story_scripts = must(cp::GalacticStoryScripts::load(files, plots));
            setup->story_players.factions = {"Alpha", "Beta"};
            setup->story_players.players = {{1, "Alpha"}, {2, "Beta"}};
            auto prepared_game = must(cp::GameSession::create(layout));
            st::Config story_config; story_config.factions = {{"ALPHA", 1}, {"BETA", 2}};
            must(prepared_game.install_story(story_config, {{1, "plot.xml"}}, plots));
            const auto prepared = configuration->configure_native_ai(prepared_game);
            expect(prepared && setup->story_scripts->uses_immediate_effects()
                && prepared_game.galactic_scripts()->story_scheduler().instances().size() == 2,
                "live preparation binds an immediate-effects plot and resident scorer with room for both");
            if (prepared) expect(bool(prepared_game.step(*executor)), "the prepared scorer and plot service their first frame");
            std::filesystem::remove_all(directory);
            setup->story_scripts.reset();
            }
            {
            // A scoring pump's Story_Event must reach the plot and the installed AI control switch.
            // Keep the scorer and the native manager real; the reward adapter below only forwards the
            // authored SWITCH_CONTROL parameters to the same runtime slot as the production adapter.
            const auto directory = std::filesystem::temp_directory_path() / ("eawr-scoring-ai-" + std::to_string(workers));
            std::filesystem::remove_all(directory);
            const auto write = [&](const std::filesystem::path& path, const std::string& value) {
                std::filesystem::create_directories(path.parent_path());
                std::ofstream out(path, std::ios::binary); out << value;
            };
            write(directory / "xml" / "gameconstants.xml",
                "<GameConstants><Game_Scoring_Script_Name>InitScoring</Game_Scoring_Script_Name></GameConstants>");
            write(directory / "scripts" / "miscellaneous" / "InitScoring.lua",
                "function Base_Definitions() ServiceRate=0 end\n"
                "function main() Story_Event('INITIALIZE_AI'); while true do coroutine.yield(true) end end\n");
            eawr::vfs::MountSpec mount; mount.layer_id = "scoring-ai-fixture"; mount.data_root = directory;
            const auto files = must(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
            namespace st = eawr::sim::galactic::story;
            st::EventDef initialize; initialize.name = "INIT"; initialize.type = "STORY_AI_NOTIFICATION";
            initialize.params[1] = {"INITIALIZE_AI"}; initialize.reward_type = "SWITCH_CONTROL";
            initialize.reward_params[0] = {"Alpha"}; initialize.reward_params[1] = {"Fixture2"};
            st::SubPlotDef plot; plot.name = "Init.xml"; plot.owner = 1; plot.events = {initialize};
            const std::vector<st::SubPlotDef> plots{plot};
            setup->story_scripts = must(cp::GalacticStoryScripts::load(files, plots));
            setup->story_players.factions = {"Alpha", "Beta"};
            setup->story_players.players = {{1, "Alpha"}, {2, "Beta"}};
            setup->story_players.campaign_name = "Fixture_Campaign";
            auto initialized_game = must(cp::GameSession::create(layout));
            st::Config story_config; story_config.factions = {{"ALPHA", 1}, {"BETA", 2}};
            must(initialized_game.install_story(story_config, {{1, "plot.xml"}}, plots));
            must(configuration->configure_native_ai(initialized_game));
            const auto initialized_manager = managers.back();
            unsigned deliveries = 0;
            initialized_game.set_story_rewards([&](auto&, const st::Triggered& record, const auto&)
                    -> eawr::core::Result<cp::GameSession::StoryRewardOutcome> {
                if (record.reward_type != "SWITCH_CONTROL") return eawr::core::Result<cp::GameSession::StoryRewardOutcome>::success({false, {}});
                ++deliveries;
                const auto switched = (*initialized_game.ai_control_switch_slot())(1, record.reward_params[1].front());
                if (!switched) return eawr::core::Result<cp::GameSession::StoryRewardOutcome>::failure(switched.error());
                return eawr::core::Result<cp::GameSession::StoryRewardOutcome>::success({switched.value().empty(), switched.value()});
            });
            expect(initialized_manager.lock()->player_type(1) == "FIXTURE", "fixture AI starts with its original type");
            must(initialized_game.step(*executor));
            expect(deliveries == 1 && initialized_manager.lock()->player_type(1) == "FIXTURE2",
                "GFS-02: the first scoring pump delivers INITIALIZE_AI and changes the native AI type in the same frame");
            expect(must(initialized_manager.lock()->record_sync_hash()) == must(initialized_manager.lock()->record_sync_hash(true)),
                "the immediate AI type switch updates the retained player record used by synchronization");
            std::filesystem::remove_all(directory);
            setup->story_scripts.reset();
            }
        }
    }
}

void prepared_restore_contracts() {
    std::string baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto layout = galactic::synthetic_galaxy({.seed = 42, .planets = 2, .players = 2, .fleets_per_player = 0});
        auto game = must(cp::GameSession::create(layout));
        auto scripts = schedulers();
        must(game.install_galactic_scripts(std::move(scripts.first), std::move(scripts.second)));
        for (unsigned frame = 0; frame < 3; ++frame) must(game.step(executor));
        const auto identities = ck::game_identities(layout);
        const auto bytes = must(ck::save_game_checkpoint(game, identities));
        auto setup = std::make_shared<cp::GalacticAiRuntimeSetup>();
        setup->executor = std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers);
        setup->content = std::make_shared<eawr::script::foc::ai::GalacticSelectionContent>();
        const auto missing = cp::prepare_galactic_ai_runtime(setup, {});
        expect(!missing && missing.error().code == "EAWR-GCAI-RUNTIME-0001"
            && missing.error().message.find("B live connectivity") != std::string::npos,
            "factory refuses absent live execution instead of prepared stand-ins");
        unsigned prepared{}, installed{}, fallback{};
        std::vector<std::shared_ptr<unsigned>> owners;
        ck::GameLoadOptions options;
        options.configure_session = [&](auto&) {
            expect(prepared == installed + 1, "fresh parent bindings are prepared before reconstruction adapters");
            return eawr::core::Result<void>::success();
        };
        options.prepare_galactic = [&]() {
            auto owner = std::make_shared<unsigned>(++prepared); owners.push_back(owner);
            return eawr::core::Result<ck::GameLoadOptions::PreparedGalacticScripts>::success({schedulers(),
                [&, owner](cp::GameSession& restored) {
                    expect(restored.galactic_scripts() && restored.completed_tick() == 3 && *owner != 0,
                        "matching native closure runs after restored Lua/world boundary");
                    ++installed; return eawr::core::Result<void>::success();
                }, {}, {}});
        };
        options.configure_native_ai = [&](auto&) { ++fallback; return eawr::core::Result<void>::success(); };
        auto first = must(ck::load_game_checkpoint(bytes, identities, options, executor));
        auto second = must(ck::load_game_checkpoint(bytes, identities, options, executor));
        expect(prepared == 2 && installed == 2 && fallback == 0 && owners[0] != owners[1],
            "each load constructs isolated binding owners and invokes only its native installer");
        expect(must(ck::save_game_checkpoint(first.session, identities)) == bytes,
            "runtime preparation preserves exact saved barrier bytes");
        std::string continuation;
        for (unsigned frame = 0; frame < 4; ++frame) {
            const auto expected = must(game.step(executor)).state_hash.get();
            expect(must(first.session.step(executor)).state_hash.get() == expected
                && must(second.session.step(executor)).state_hash.get() == expected,
                "first and later resumed services equal uninterrupted state");
            continuation += expected;
        }
        if (baseline.empty()) baseline = continuation;
        else expect(baseline == continuation, "prepared native load continuation equals on 1/2/4/8");
        options.prepare_galactic = [] {
            return eawr::core::Result<ck::GameLoadOptions::PreparedGalacticScripts>::success({schedulers(), {}, {}, {}});
        };
        expect(!ck::load_game_checkpoint(bytes, identities, options, executor), "prepared runtime missing native closure refuses before publication");
    }
}

// #7017: the staging dialog's level reaches the galactic AI players. A solo start maps the level to the entry the campaign's own
// AI types author for it (the lobby's pick), and the AI selection then runs every AI player at that level; the human player is
// never selected, so it gets no adjustment (CGS-26, WGA-177/178).
void solo_difficulty_level_contracts() {
    namespace ai = eawr::script::foc::ai;
    eawr::data::galactic::GalacticData data;
    for (const auto& name : {"Azure", "Copper", "Jade", "Rogue"}) {
        eawr::data::galactic::Faction faction; faction.name = name;
        faction.is_neutral = std::string_view(name) == "Rogue";
        faction.enemies = {"Azure", "Copper", "Jade", "Rogue"};
        data.factions.push_back(std::move(faction));
    }
    eawr::data::galactic::Planet planet; planet.name = "Home"; planet.behaviors = {"PLANET"};
    planet.galactic_position = eawr::data::galactic::Position{};
    data.planets.push_back(planet);
    data.constants = {{"MaximumFleetMovementDistance", "10", eawr::sim::math::Fixed::from_integer(10).value()},
        {"Fiscal_Cycle_Time_In_Secs", "45", eawr::sim::math::Fixed::from_integer(45).value()}};
    eawr::data::galactic::Campaign campaign; campaign.name = "Solo_Levels"; campaign.locations = {"Home"}; campaign.planets = {"Home"};
    campaign.ai_player_control = {{"Copper", "BuilderPlayer"}, {"Jade", "OtherPlayer"}};
    data.campaigns.push_back(campaign);
    cp::CampaignSetupOptions options; options.seed = 42;
    for (galactic::PlayerId id = 1; id <= 4; ++id) {
        options.players.push_back({{id, id, 0}, data.factions[id - 1].name, true});
        options.seats.push_back({galactic::SeatId{id}, id, id == 1 ? galactic::SeatKind::human : galactic::SeatKind::ai,
            id - 1, true, id == 1 ? 1U : 0U});
    }
    ai::AiData ai_data;
    for (const auto& assignment : campaign.ai_player_control) {
        ai::PlayerType type; type.name = assignment.name;
        type.difficulty.emplace("EASY", "SOLO_EASY");
        type.difficulty.emplace("NORMAL", "SOLO_NORMAL");
        type.difficulty.emplace("HARD", "SOLO_HARD");
        ai_data.players.emplace(ai::upper_case(type.name), std::move(type));
    }
    const cp::LobbyAiLevels levels = [&](std::string_view type) {
        std::array<std::string, 3> out;
        const auto found = ai_data.players.find(ai::upper_case(type));
        if (found == ai_data.players.end()) return out;
        std::size_t slot = 0;
        for (const char* level : {"EASY", "NORMAL", "HARD"}) {
            const auto mapped = found->second.difficulty.find(level);
            if (mapped != found->second.difficulty.end()) out[slot] = mapped->second;
            ++slot;
        }
        return out;
    };
    const auto plan = must(cp::plan_campaign_setup(data, {}, campaign.name, options));
    for (const auto& [level, entry, expected] : {std::tuple<const char*, const char*, const char*>{"easy", "SOLO_EASY", "EASY"},
            {"normal", "SOLO_NORMAL", "NORMAL"}, {"hard", "SOLO_HARD", "HARD"}, {"Hard", "SOLO_HARD", "HARD"},
            {"", "SOLO_NORMAL", "NORMAL"}, {"nightmare", "SOLO_NORMAL", "NORMAL"}}) {
        const auto name = cp::solo_difficulty_entry(data, campaign.name, level, levels);
        expect(ai::upper_case(name) == entry, "#7017 the staging level maps to the entry the campaign's AI types author for it");
        const auto selected = must(cp::select_live_galactic_ai_players(data, plan, ai_data, name));
        expect(selected.size() == 2 && selected[0].difficulty == expected && selected[1].difficulty == expected,
            "#7017 every galactic AI player of a solo start runs at the chosen level");
        expect(std::none_of(selected.begin(), selected.end(), [](const auto& player) { return player.player == galactic::PlayerId{1}; }),
            "#7017 the human player is never given an AI adjustment");
    }
    // A campaign whose types author nothing for the level (or no list at all) plays the level's stock name (CGS-26).
    expect(cp::solo_difficulty_entry(data, campaign.name, "hard", {}) == "Hard_Default"
            && cp::solo_difficulty_entry(data, campaign.name, "easy", {}) == "Easy_Default"
            && cp::solo_difficulty_entry(data, campaign.name, "normal", {}) == "Normal_Default",
        "#7017 without authored entries the three levels use the stock names");
    expect(cp::solo_difficulty_entry(data, "No_Such_Campaign", "easy", levels) == "Easy_Default",
        "#7017 an unknown campaign name falls back to the stock name, it never throws");
    ai_data.players.at("BUILDERPLAYER").difficulty.erase("EASY");
    ai_data.players.at("OTHERPLAYER").difficulty.erase("EASY");
    expect(cp::solo_difficulty_entry(data, campaign.name, "easy", levels) == "Easy_Default"
            && cp::solo_difficulty_entry(data, campaign.name, "hard", levels) == "SOLO_HARD",
        "#7017 a level the types do not author falls back alone, the others keep their authored entries");
}
void authored_selection_contracts() {
    namespace ai = eawr::script::foc::ai;
    eawr::data::galactic::GalacticData data;
    for (const auto& name : {"Azure", "Copper", "Jade", "Rogue"}) {
        eawr::data::galactic::Faction faction; faction.name = name;
        faction.is_neutral = std::string_view(name) == "Rogue";
        faction.is_playable = !*faction.is_neutral;
        faction.enemies = {"Azure", "Copper", "Jade", "Rogue"};
        data.factions.push_back(std::move(faction));
    }
    eawr::data::galactic::Planet planet; planet.name = "Home"; planet.behaviors = {"PLANET"};
    planet.galactic_position = eawr::data::galactic::Position{};
    data.planets.push_back(planet);
    data.constants = {{"MaximumFleetMovementDistance", "10", eawr::sim::math::Fixed::from_integer(10).value()},
        {"Fiscal_Cycle_Time_In_Secs", "45", eawr::sim::math::Fixed::from_integer(45).value()}};
    eawr::data::galactic::Campaign campaign; campaign.name = "Renamed"; campaign.locations = {"Home"}; campaign.planets = {"Home"};
    campaign.ai_player_control = {{"azure", "QuietPlayer"}, {"copper", "BuilderPlayer"}, {"jade", "OtherPlayer"}, {"rogue", "NoPlans"}};
    campaign.starting_forces = {{"Azure", "Home", "Ship"}, {"Copper", "Home", "Ship"}, {"Jade", "Home", "Ship"}};
    data.campaigns.push_back(campaign);
    cp::CampaignSetupOptions options; options.seed = 42;
    eawr::units::GalacticTypeTable types;
    auto& ship = types.types.emplace_back();
    ship.name = "Ship"; ship.object_class = "SpaceUnit";
    options.types = {{1, ship.name}};
    for (galactic::PlayerId id = 1; id <= 4; ++id) {
        options.players.push_back({{id, id, 0}, data.factions[id - 1].name, true});
        options.seats.push_back({galactic::SeatId{id}, id, id == 1 ? galactic::SeatKind::human : galactic::SeatKind::ai,
            id - 1, true, id == 1 ? 1U : 0U});
    }
    ai::AiData ai_data;
    for (const auto& assignment : campaign.ai_player_control) {
        ai::PlayerType type; type.name = assignment.name;
        type.difficulty.emplace("HARD", "MOD_CHALLENGE");
        ai_data.players.emplace(ai::upper_case(type.name), std::move(type));
    }
    const auto setup = [&] { return must(cp::plan_campaign_setup(data, types, campaign.name, options)); };
    const auto select = [&] {
        auto plan = setup();
        return must(cp::select_live_galactic_ai_players(data, plan, ai_data, "mod_challenge"));
    };
    auto selected = select();
    expect(selected.size() == 2 && selected[0].player == galactic::PlayerId{2} && selected[0].player_type == "BuilderPlayer"
        && selected[1].player_type == "OtherPlayer" && selected[0].difficulty == "HARD",
        "renamed campaign/types select actual AI seats, excluding Neutral controller metadata");
    expect(selected[0].human == galactic::PlayerId{1} && selected[0].enemy == galactic::PlayerId{1} && selected[1].enemy == galactic::PlayerId{1},
        "galactic context prefers the active human enemy over later AI and rogue players");
    ai::PlayerType unrelated; unrelated.name = "UnrelatedModPlayer";
    unrelated.difficulty.emplace("MEDIUM", "MOD_CHALLENGE");
    unrelated.difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    ai_data.players.emplace(ai::upper_case(unrelated.name), std::move(unrelated));
    ai_data.players.at("NOPLANS").difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    ai_data.players.at("QUIETPLAYER").difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    selected = select();
    expect(selected.size() == 2 && selected[0].difficulty == "HARD" && selected[1].difficulty == "HARD",
        "unrelated ambiguous mod, human and Neutral player types cannot block installed AI seats");
    ai_data.players.at("NOPLANS").difficulty.erase("NORMAL");
    ai_data.players.at("QUIETPLAYER").difficulty.erase("NORMAL");
    ai_data.players.at("BUILDERPLAYER").difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    auto ambiguous_plan = setup();
    expect(!cp::select_live_galactic_ai_players(data, ambiguous_plan, ai_data, "mod_challenge"),
        "ambiguity in an installed AI player type still refuses");
    ai_data.players.at("BUILDERPLAYER").difficulty.erase("NORMAL");
    ai_data.players.at("OTHERPLAYER").difficulty.erase("HARD");
    ai_data.players.at("OTHERPLAYER").difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    expect(!cp::select_live_galactic_ai_players(data, ambiguous_plan, ai_data, "mod_challenge"),
        "conflicting difficulty levels between installed AI player types still refuse");
    ai_data.players.at("OTHERPLAYER").difficulty.erase("NORMAL");
    ai_data.players.at("OTHERPLAYER").difficulty.emplace("HARD", "MOD_CHALLENGE");
    options.seats[0].kind = galactic::SeatKind::ai; options.seats[0].human_side_id = 0;
    selected = select();
    expect(selected.size() == 3 && !selected[0].human && selected[0].enemy == galactic::PlayerId{3} && selected[1].enemy == galactic::PlayerId{3},
        "no human context uses last non-rogue enemy");
    data.campaigns.front().starting_forces.pop_back();
    selected = select();
    expect(selected.size() == 3 && selected[0].enemy == galactic::PlayerId{2},
        "Azure skips Jade when Jade owns nothing at the start");
    data.campaigns.front().starting_forces = campaign.starting_forces;
    data.factions[2].is_playable = false;
    selected = select();
    expect(selected.size() == 3 && selected[0].enemy == galactic::PlayerId{2},
        "Azure skips non-playable Jade under AI control even with a starting force");
    options.seats[2].kind = galactic::SeatKind::human; options.seats[2].human_side_id = 3;
    selected = select();
    expect(selected.size() == 2 && selected[0].enemy == galactic::PlayerId{3},
        "Azure chooses non-playable Jade when a human controls it");
    options.seats[2].kind = galactic::SeatKind::ai; options.seats[2].human_side_id = 0;
    data.factions[2].is_playable = true;
    options.seats[2].active = false; options.players[2].active = false;
    ai_data.players.at("OTHERPLAYER").difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    selected = select();
    expect(selected.size() == 2 && selected[0].enemy == galactic::PlayerId{2} && selected[1].enemy == galactic::PlayerId{1},
        "inactive players/controllers cannot acquire AI or enemy contexts");
    ai_data.players.at("QUIETPLAYER").difficulty.clear();
    ai_data.players.at("QUIETPLAYER").difficulty.emplace("HARD", "MOD_QUIET_ADJUSTMENT");
    selected = select();
    expect(selected.size() == 2 && selected[0].difficulty == "HARD" && selected[1].difficulty == "HARD",
        "CGS-07 a player type that authors another adjustment for the chosen level plays that level");
    const auto plan = setup();
    expect(!cp::select_live_galactic_ai_players(data, plan, ai_data, "Missing_Adjustment"),
        "missing difficulty mapping refuses instead of assuming Normal");
    // #6858: retail has no adjustment-name matching: the level is Easy/Normal/Hard and a type that authors no adjustment for it
    // plays on the dummy one. A campaign whose types author only a mod's own names still starts at the level a stock name
    // ("Normal_Default") stands for; a name that is neither authored nor a stock name still refuses (above).
    for (const auto& [name, expected] : {std::pair<const char*, const char*>{"Normal_Default", "NORMAL"}, {"Easy_Default", "EASY"},
            {"hard_default", "HARD"}}) {
        selected = must(cp::select_live_galactic_ai_players(data, plan, ai_data, name));
        expect(selected.size() == 2 && selected[0].difficulty == expected && selected[1].difficulty == expected,
            "#6858 a stock adjustment name no selected type authors resolves to its stock level for a campaign");
    }
    ai_data.players.at("BUILDERPLAYER").difficulty.emplace("NORMAL", "NORMAL_DEFAULT");
    ai_data.players.at("OTHERPLAYER").difficulty.emplace("EASY", "NORMAL_DEFAULT");
    selected = must(cp::select_live_galactic_ai_players(data, plan, ai_data, "Normal_Default"));
    expect(selected.size() == 2 && selected[0].difficulty == "NORMAL" && selected[1].difficulty == "NORMAL",
        "#6858 conflicting authored levels of a stock name resolve by the stock name instead of refusing");
}
namespace {
struct MpSelectionFixture {
    eawr::data::galactic::GalacticData data;
    eawr::script::foc::ai::AiData ai;
    cp::CampaignSetupOptions options;

    MpSelectionFixture() {
        namespace ai_data = eawr::script::foc::ai;
        for (const auto& name : {"Azure", "Copper", "Jade", "Rogue", "Ambient"}) {
            eawr::data::galactic::Faction faction; faction.name = name;
            faction.is_neutral = std::string_view(name) == "Rogue";
            faction.is_playable = std::string_view(name) != "Rogue" && std::string_view(name) != "Ambient";
            if (*faction.is_playable) faction.basic_ai = std::string(name) + "_Mod_Controller";
            data.factions.push_back(std::move(faction));
        }
        eawr::data::galactic::Planet planet; planet.name = "Home"; planet.behaviors = {"PLANET"};
        planet.galactic_position = eawr::data::galactic::Position{}; data.planets.push_back(planet);
        data.constants = {{"MaximumFleetMovementDistance", "10", eawr::sim::math::Fixed::from_integer(10).value()},
            {"Fiscal_Cycle_Time_In_Secs", "45", eawr::sim::math::Fixed::from_integer(45).value()}};
        eawr::data::galactic::Campaign campaign; campaign.name = "Mod_Multiplayer";
        campaign.is_multiplayer = true; campaign.locations = {"Home"}; campaign.planets = {"Home"};
        data.campaigns.push_back(std::move(campaign));
        options.mode = cp::CampaignSetupMode::multiplayer; options.seed = 42;
        for (galactic::PlayerId id = 1; id <= data.factions.size(); ++id) {
            const auto& faction = data.factions[id - 1];
            options.players.push_back({{id, id, 0}, faction.name, true});
            options.seats.push_back({galactic::SeatId{id}, id, id == 1 ? galactic::SeatKind::human : galactic::SeatKind::ai,
                id - 1, true, id == 1 ? 1U : 0U});
            if (id == 2 || id == 3) {
                ai_data::PlayerType type; type.name = faction.basic_ai;
                type.difficulty.emplace("HARD", "MOD_CHALLENGE");
                type.difficulty.emplace("EASY", "MOD_GENTLE");
                ai.players.emplace(ai_data::upper_case(type.name), std::move(type));
            }
        }
        // The adjustments the two types author exist in the mounted difficulty data (an undefined one plays as the dummy).
        ai.difficulties.emplace("MOD_CHALLENGE", ai_data::Difficulty{});
        ai.difficulties.emplace("MOD_GENTLE", ai_data::Difficulty{});
    }
    auto select(std::string_view difficulty = "mod_challenge") const {
        const auto plan = must(cp::plan_campaign_setup(data, {}, data.campaigns.front().name, options));
        return cp::select_live_galactic_ai_players(data, plan, ai, difficulty);
    }
};
}

void mp_ai_uses_authored_faction_basic_ai() {
    MpSelectionFixture fixture;
    // A multiplayer entry that authors no row for a faction (stock authors none) keeps the faction's own Basic_AI; a row for a
    // faction held by a human is never read.
    fixture.data.campaigns.front().ai_player_control = {{"Azure", "Unresolved_Solo_Controller"}};
    const auto selected = must(fixture.select());
    expect(selected.size() == 2 && selected[0].player == galactic::PlayerId{2}
        && selected[0].player_type == "Copper_Mod_Controller" && selected[1].player_type == "Jade_Mod_Controller",
        "GCMP-AI-01 an entry with no row for an AI faction keeps that faction's own mod-authored Basic_AI");
    // #8289: the entry's own AI_Player_Control row for an AI-seated playable faction is the single-player GC AI.
    fixture.data.campaigns.front().ai_player_control = {{"Copper", "Jade_Mod_Controller"}};
    const auto assigned = must(fixture.select());
    expect(assigned.size() == 2 && assigned[0].player_type == "Jade_Mod_Controller" && assigned[1].player_type == "Jade_Mod_Controller",
        "#8289 an AI-seated playable faction runs the AI_Player_Control type its entry names for it, not its Basic_AI");
    const auto& campaign = fixture.data.campaigns.front();
    expect(cp::ai_controller_choice(fixture.data, campaign, cp::CampaignRulesFlavour::multiplayer, "Copper").type == "Jade_Mod_Controller"
        && cp::ai_controller_choice(fixture.data, campaign, cp::CampaignRulesFlavour::multiplayer, "Jade").type == "Jade_Mod_Controller",
        "#8289 the lobby's row choice and the start read the same controller type");
    auto starter = campaign;
    starter.starting_active_player = "Copper";
    expect(cp::ai_controller_choice(fixture.data, starter, cp::CampaignRulesFlavour::multiplayer, "Copper").type == "Copper_Mod_Controller",
        "#8289 the entry's starter row names the human side's type: an AI seat on that faction keeps its Basic_AI");
    fixture.data.campaigns.front().ai_player_control = {{"Copper", "Unresolved_Solo_Controller"}};
    const auto unresolved = fixture.select();
    expect(!unresolved && unresolved.error().message == "galactic AI provider absent: authored AI player type",
        "#8289 an authored row naming no defined AI player type refuses like any other authored assignment");
    // WGA-80, WGS-136: the type the campaign assigns a faction, whoever holds its seat (a human's perception reads it).
    auto assignment = campaign;
    assignment.ai_player_control = {{"Azure", "First"}, {"Azure", ""}, {"AZURE", "Second"}, {"Copper", "First"}, {"Copper", "human"}};
    expect(cp::campaign_assigned_ai_type(assignment, "Azure") == "Second" && cp::campaign_assigned_ai_type(assignment, "Copper").empty()
        && cp::campaign_assigned_ai_type(assignment, "Jade").empty(),
        "#13332 the last complete pair assigns the type, `Human` takes it away, and a faction without a pair has none");
    fixture.options.rules_flavour = cp::CampaignRulesFlavour::single_player;
    expect(!fixture.select(), "networked SP rules resolve authored AI_Player_Control instead of Basic_AI");
    fixture.data.campaigns.front().ai_player_control = {{"Copper", "Jade_Mod_Controller"}};
    const auto authored_sp = must(fixture.select());
    expect(authored_sp.size() == 1 && authored_sp.front().player == galactic::PlayerId{2}
        && authored_sp.front().player_type == "Jade_Mod_Controller",
        "SP rules keep authored controller selection independently of multiplayer transport");
    fixture.options.rules_flavour.reset();
    fixture.data.campaigns.front().ai_player_control = {{"Copper", "Unresolved_Solo_Controller"}};
    // Mode is an agreed runtime input, not campaign menu metadata.
    fixture.options.mode = cp::CampaignSetupMode::single_player;
    expect(!fixture.select(), "single-player still resolves its authored pair, even on an MP-listed definition");
    fixture.data.campaigns.front().ai_player_control.clear();
    expect(must(fixture.select()).empty(), "single-player does not borrow the multiplayer Basic_AI extension");
}

void shared_story_local_player_needs_sp_rules_and_one_human() {
    MpSelectionFixture fixture;
    const auto plan_for = [&] { return must(cp::plan_campaign_setup(fixture.data, {}, fixture.data.campaigns.front().name, fixture.options)); };
    // Multiplayer flavour with one human observer: no shared local player, whatever the seat count.
    expect(fixture.options.rules_flavour != cp::CampaignRulesFlavour::single_player
        && plan_for().human_observers().size() == 1 && !cp::shared_story_local_player(plan_for()),
        "co-op: multiplayer rules with one human observer give no shared local player");
    fixture.options.rules_flavour = cp::CampaignRulesFlavour::single_player;
    const auto shared = cp::shared_story_local_player(plan_for());
    expect(shared && *shared == galactic::PlayerId{1}, "co-op: single-player rules with one human observer share that faction as local");
    fixture.options.mode = cp::CampaignSetupMode::single_player;
    expect(!cp::shared_story_local_player(plan_for()), "single-player mode keeps the per-run local player, no shared one");
}

void mp_ai_uses_agreed_difficulty_mapping() {
    MpSelectionFixture fixture;
    const auto hard = must(fixture.select("mOd_ChAlLeNgE"));
    const auto easy = must(fixture.select("mod_gentle"));
    expect(hard.size() == 2 && easy.size() == 2 && hard[0].difficulty == "HARD" && hard[1].difficulty == "HARD"
        && easy[0].difficulty == "EASY" && easy[1].difficulty == "EASY",
        "GCMP-AI-02 resolves the global agreed adjustment through every selected type's authored mapping");
    expect(must(fixture.select("mOd_ChAlLeNgE")) == hard, "independent selection yields canonical identical controller inputs");
    // #8290: a type that authors other names than the stock ones (a skirmish-style Easy/Medium/Hard set) finds its level through
    // the names it authors, and each player runs the entry its OWN type has for that level.
    auto& copper = fixture.ai.players.at("COPPER_MOD_CONTROLLER");
    copper.difficulty.clear(); copper.difficulty.emplace("EASY", "MOD_GENTLE"); copper.difficulty.emplace("NORMAL", "MOD_STEADY");
    copper.difficulty.emplace("HARD", "MOD_CHALLENGE");
    fixture.ai.difficulties.emplace("MOD_STEADY", eawr::script::foc::ai::Difficulty{});
    const auto steady = must(fixture.select("mod_steady"));
    expect(steady.size() == 2 && steady[0].difficulty == "NORMAL" && steady[1].difficulty == "NORMAL",
        "#8290 a name only one selected type authors, for its Normal entry, is the Normal level for every AI player");
    const auto gentle = must(fixture.select("MOD_GENTLE"));
    expect(gentle.size() == 2 && gentle[0].difficulty == "EASY" && gentle[1].difficulty == "EASY",
        "#8290 a name two types author for the same level is that level");
}

void mp_ai_preserves_human_inactive_and_ambient_absence() {
    MpSelectionFixture fixture;
    // Human Azure's Basic_AI is intentionally unresolved; ambient factions omit it.
    fixture.options.players[2].active = false; fixture.options.seats[2].active = false;
    const auto selected = must(fixture.select());
    expect(selected.size() == 1 && selected.front().player == galactic::PlayerId{2},
        "GCMP-AI-03 excludes humans, inactive AI and Neutral, leaving unauthored ambient controllers absent");
    fixture.data.campaigns.front().ai_player_control = {{"Ambient", "Copper_Mod_Controller"}};
    const auto authored = must(fixture.select());
    expect(authored.size() == 2 && authored.back().player == galactic::PlayerId{5},
        "GCMP-AI-03 preserves a nonplayable ambient faction's explicit campaign assignment");
}

void mp_ai_refuses_unsupported_playable_inputs() {
    MpSelectionFixture fixture;
    fixture.data.factions[1].basic_ai.clear();
    auto missing = fixture.select();
    expect(!missing && missing.error().code == "EAWR-GCAI-RUNTIME-0001"
        && missing.error().message == "galactic AI provider absent: multiplayer playable faction Basic_AI",
        "GCMP-AI-04 names missing playable Basic_AI rather than installing a stock fallback");
    fixture.data.factions[1].basic_ai = "Unknown_Mod_Controller";
    missing = fixture.select();
    expect(!missing && missing.error().message == "galactic AI provider absent: authored AI player type",
        "GCMP-AI-04 refuses an unresolved authored Basic_AI reference");
    fixture.data.factions[1].basic_ai = "Copper_Mod_Controller";
    // #8290: a room's agreed name no type authors is never a refusal: it plays Normal, each type on its own Normal entry (or the
    // dummy adjustment when it has none), and a stock name is the level it stands for.
    const auto unsupported = must(fixture.select("mod_unsupported"));
    expect(unsupported.size() == 2 && unsupported[0].difficulty == "NORMAL" && unsupported[1].difficulty == "NORMAL",
        "#8290 an unknown agreed difficulty name runs the Normal level instead of refusing the start");
    fixture.ai.players.at("COPPER_MOD_CONTROLLER").difficulty.emplace("NORMAL", "MOD_CHALLENGE");
    const auto both = must(fixture.select());
    expect(both.size() == 2 && both[0].difficulty == "NORMAL" && both[1].difficulty == "NORMAL",
        "#8290 a name one type maps to two levels is not a level of its own: Normal, never a refusal");
    const auto stock = must(fixture.select("Hard_Default"));
    expect(stock.size() == 2 && stock[0].difficulty == "HARD" && stock[1].difficulty == "HARD",
        "#8290 a stock name no selected type authors is the level it stands for in a room too");
}
} // namespace galactic_campaign_stock_test
