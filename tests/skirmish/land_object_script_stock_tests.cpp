// WLEN-57: sample placed capture scripts with cash and garrison rewards from mounted data.
// Inject the owner change at a known tick to isolate the script. The synthetic lifecycle
// test exercises the capture radius, transition and loss of influence.
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/core/text.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_scripts.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/scene/scene.hpp"
#include "../support/check.hpp"
#include "../support/env.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;

testing::Checker checks;
void expect(const bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }
template<class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    return std::move(value).value();
}

struct Prepared {
    skirmish::Fixture fixture;
    units::UnitTables tables;
    skirmish::LandStartInputs inputs;
    skirmish::LandStart land;
};

struct Outcome {
    bool found{};          // the structure exists in the start
    bool alive_at_end{};
    std::uint64_t gone_tick{};
    std::int64_t credits{}; // owner's credits (raw fixed) at the last frame
    std::size_t diagnostics{}, grants{}, spawned{};
    bool changed{}, destroyed{};
};

Outcome run(const Prepared& start, const vfs::Vfs& files, const std::string& type_name, const bool owned, const std::uint64_t frames,
    std::uint64_t& owner_tick) {
    Outcome out;
    const auto type = battle::type_id(type_name);
    auto ai = take(platform::live_land_ai(start.land, start.inputs, start.tables, files));
    auto world = take(TacticalSession::create(start.land.start.setup, start.land.content));
    auto session = take(ai.scripts->wrap(std::move(world)));
    sim::EntityId target = 0;
    for (const auto& unit : session.world().units())
        if (unit.type_id == type) { target = unit.entity_id; break; }
    out.found = target != 0;
    if (!out.found) return out;
    PlayerId owner = 0;
    for (const auto& player : start.land.start.players) if (player.lobby) { owner = player.player.player_id; break; }
    const platform::ThreadWorkerAdapter executor(2);
    owner_tick = 5;
    for (std::uint64_t frame = 1; frame <= frames; ++frame) {
        std::vector<PlayerCommand> input;
        if (owned && frame == owner_tick) input.push_back(PlayerCommand{{frame - 1, owner, 1}, {target}, ScriptChangeOwnerPayload{owner}});
        auto stepped = take(session.step(executor, input));
        out.diagnostics += stepped.refused_input.size() + stepped.scripts.diagnostics.size() + stepped.world.diagnostics.size();
        out.diagnostics += stepped.scripts.thread_failures.size();
        for (const auto& route : stepped.script_input) if (!route.submitted) ++out.diagnostics;
        for (const auto& event : stepped.world.snapshot->events()) {
            if (event.kind == EventKind::object_owner_changed && event.unit == target && event.player == owner) out.changed = true;
            if (event.kind == EventKind::unit_destroyed && event.unit == target) out.destroyed = true;
            if (event.kind == EventKind::order_accepted && event.order == OrderKind::credit_grant && event.player == owner) ++out.grants;
            if (event.kind == EventKind::reinforcement_unloaded && event.player == owner) {
                const auto company = session.world().unit_state(event.unit);
                const auto& land = start.land.content.land;
                if (!company || std::none_of(land.starting_garrisons.begin(), land.starting_garrisons.end(), [&](const auto& row) {
                        return row.type == type && row.company == company->type_id;
                    })) continue;
                ++out.spawned;
                const auto binding = std::find_if(land.companies.begin(), land.companies.end(),
                    [&](const auto& row) { return row.type == company->type_id; });
                if (binding == land.companies.end() || !binding->company.direct_object) continue;
                const auto& motion = *session.world().land_movement();
                expect(binding->members.size() == 1 && binding->members.front().type != company->type_id
                        && !session.world().durability_state(event.unit)
                        && std::count_if(motion.members().begin(), motion.members().end(), [&](const auto& member) {
                            if (motion.squads()[member.squad].object != event.unit) return false;
                            const auto body = session.world().unit_state(member.object);
                            return body && body->owner == owner && body->type_id == binding->members.front().type;
                        }) == 1, type_name + ": the released root controls one physical member of the expected type");
            }
        }
        if (!out.gone_tick && !session.world().unit_state(target)) out.gone_tick = frame;
    }
    out.alive_at_end = session.world().unit_state(target).has_value();
    for (const auto& ledger : session.world().ledgers())
        if (ledger.player == owner) out.credits = ledger.credits.raw();
    return out;
}

int installed() {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const auto maps = take(skirmish::land_setup_maps(filesystem, loaded.catalog));
    std::vector<std::string> lobby;
    for (const auto& entry : skirmish::setup_factions(loaded.catalog)) lobby.push_back(entry.name);
    if (lobby.size() < 2) { expect(false, "the catalog has two playable lobby factions"); return checks.finish(); }
    scene::VfsAssetCache cache(filesystem);

    // Check both authored variants even when the first map with a release
    // places only one. The map sample below still exercises the live script.
    {
        units::LoadInput load;
        load.domain = BattleDomain::land; load.catalog = &loaded.catalog;
        load.filesystem = &filesystem; load.model = cache.access().model;
        load.types = {"Secondary_Heavy_Factory_E", "Secondary_Heavy_Factory_R"};
        load.obstacles = load.types;
        skirmish::LandStartInputs inputs;
        inputs.pad_tables = take(units::load_unit_tables(load));
        auto gates = take(skirmish::authored_land_content_inputs(inputs.pad_tables));
        gates.collision_class_order.clear();
        const auto offered = skirmish::land_offered_companies(inputs, {});
        skirmish::add_offered_collision_classes(gates, inputs, offered);
        const auto bound = take(skirmish::build_land_bindings(inputs.pad_tables, {}, gates, offered));
        const auto check_factory = [&](const std::string& factory, const std::string& member) {
            const auto* source = inputs.pad_tables.find(factory);
            const auto* body = inputs.pad_tables.find(member);
            const auto id = battle::type_id(member);
            const auto& rows = bound.land.starting_garrisons;
            const auto direct = std::find_if(bound.land.companies.begin(), bound.land.companies.end(), [&](const auto& binding) {
                return binding.company.direct_object && binding.members.size() == 1 && binding.members.front().type == id
                    && core::iequals(binding.company.members.front().type, member);
            });
            expect(source && !source->lua_script.empty() && source->spawner && body && direct != bound.land.companies.end()
                    && std::count_if(rows.begin(), rows.end(), [&](const auto& row) {
                        return row.type == battle::type_id(factory) && row.company == direct->type && row.count == 5;
                    }) == 1, factory + ": the installed script has its five starting units");
            if (!body || direct == bound.land.companies.end()) return;
            // The live frame uses member type IDs for growing slots and unit rows for models and pick shapes.
            expect(!body->model_path.empty() && body->selectable && !body->selection_denied
                    && direct->type == battle::type_id(direct->company.id) && direct->type != id
                    && std::none_of(inputs.pad_tables.units.begin(), inputs.pad_tables.units.end(),
                        [&](const auto& unit) { return battle::type_id(unit.id) == direct->type; })
                    && std::none_of(inputs.pad_tables.land_companies.begin(), inputs.pad_tables.land_companies.end(),
                        [&](const auto& company) {
                            return std::any_of(company.members.begin(), company.members.end(),
                                [&](const auto& part) { return battle::type_id(part.type) == direct->type; });
                        }), factory + ": only the physical member has a model and a pick shape");
        };
        check_factory(load.types[0], "Pod_Walker_Empire");
        check_factory(load.types[1], "Swamp_Speeder_R");
    }

    const auto prepare = [&](const std::string& map_path) -> std::unique_ptr<Prepared> {
        auto prepared = std::make_unique<Prepared>();
        auto& fixture = prepared->fixture;
        // Two human seats: nothing but the object script host can run scripts.
        fixture.map = map_path; fixture.seed = 9238;
        fixture.slots = {{1, lobby[0], 0, true, {}}, {2, lobby[1], 1, true, {}}};
        units::UnitTables empty;
        const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, empty));
        fixture.map_sha256 = discovered.common.map_sha256;
        fixture.match = discovered.common.match_defaults;
        units::LoadInput load;
        load.domain = BattleDomain::land; load.catalog = &loaded.catalog;
        load.filesystem = &filesystem; const auto access = cache.access(); load.model = access.model;
        std::set<std::string> requested;
        for (const auto& slot : fixture.slots) {
            const auto faction = std::find_if(discovered.factions.begin(), discovered.factions.end(),
                [&](const auto& row) { return row.faction == slot.faction; });
            if (faction != discovered.factions.end()) requested.insert(faction->forces.begin(), faction->forces.end());
        }
        if (requested.empty()) return nullptr;
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        for (const auto& company : prepared->tables.land_companies)
            for (const auto& member : company.members) requested.insert(member.type);
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        prepared->inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, prepared->tables));
        const auto gates = take(skirmish::authored_land_content_inputs(prepared->tables));
        prepared->land = take(skirmish::build_land_start(fixture, prepared->inputs, gates));
        return prepared;
    };

    // Select by the actions in the XML-referenced module, so aliases and variants
    // are tested with the same data path as the original placement.
    struct Sample { std::string type; std::shared_ptr<Prepared> start; bool pays{}; };
    std::vector<Sample> samples;
    std::set<std::string> seen;
    bool cash = false, garrison = false;
    for (const auto& map : maps) {
        if (!map.unavailable.empty() || map.teams.size() < 2) continue;
        const std::shared_ptr<Prepared> start = prepare(map.path);
        if (!start) continue;
        for (const auto& row : start->inputs.static_tables.land_static_objects) {
            if (!row.capture_point || row.lua_script.empty() || seen.contains(row.id)) continue;
            const auto bytes = filesystem.open("data/scripts/gameobject/" + row.lua_script + ".lua");
            if (!bytes) continue;
            std::string source(bytes.value().size(), '\0');
            std::transform(bytes.value().begin(), bytes.value().end(), source.begin(),
                [](std::byte value) { return static_cast<char>(value); });
            if (source.find("Take_Damage") == std::string::npos) continue;
            const bool pays = source.find("Give_Money") != std::string::npos;
            if (!pays && source.find("Set_Garrison_Spawn") == std::string::npos) continue;
            const auto& units = start->land.start.setup.units;
            if (std::none_of(units.begin(), units.end(),
                    [&](const auto& unit) { return unit.type_id == battle::type_id(row.id); })) continue;
            seen.insert(row.id);
            samples.push_back({row.id, start, pays});
            if (pays) cash = true;
            else garrison = true;
        }
        if (cash && garrison) break;
    }
    expect(cash && garrison, "stock maps place scripted cash and garrison rewards");
    for (const auto& sample : samples) {
        const auto* row = sample.start->inputs.pad_tables.find(sample.type);
        expect(row && !row->lua_script.empty(), sample.type + ": the placed object carries its XML script");
        if (!sample.pays) {
            const auto& land = sample.start->land;
            const auto& rows = land.content.land.starting_garrisons;
            expect(std::any_of(rows.begin(), rows.end(), [&](const auto& release) {
                return release.type == battle::type_id(sample.type) && release.count > 0;
            }), sample.type + ": the map start retained a bound release");
        }
        const std::uint64_t frames = sample.pays ? 400 : 1500;
        std::uint64_t owner_tick = 0, unused = 0;
        const auto control = run(*sample.start, filesystem, sample.type, false, frames, unused);
        const auto owned = run(*sample.start, filesystem, sample.type, true, frames, owner_tick);
        expect(control.found && owned.found, sample.type + ": the placed structure exists in the land world");
        expect(control.alive_at_end && control.gone_tick == 0 && control.diagnostics == 0,
            sample.type + ": nobody owns it, so the script keeps waiting and the structure stays");
        expect(owned.changed && owned.destroyed && !owned.alive_at_end && owned.gone_tick > owner_tick && owned.diagnostics == 0,
            sample.type + ": the script destroys its structure after its first playable owner (no script diagnostics)");
        if (sample.pays)
            expect(owned.grants == 1 && control.grants == 0 && owned.credits > control.credits,
                sample.type + ": only the first playable owner receives the payment");
        else {
            expect(owned.spawned > 0 && control.spawned == 0, sample.type + ": the authored starting company arrives");
            const auto& land = sample.start->land.content.land;
            std::size_t expected = 0;
            for (const auto& release : land.starting_garrisons)
                if (release.type == battle::type_id(sample.type)) expected += release.count;
            expect(owned.spawned == expected, sample.type + ": every authored release arrives exactly once");
        }
    }
    return checks.finish();
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") return installed();
        std::cout << "SKIPPED: the stock land object script test needs --installed\n";
        return 77;
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << "\n"; return 1; }
}
