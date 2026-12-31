// WLAI-41: the stock land AI can buy from its own buildable list. For every lobby faction in the AI seat, on the first stock
// two-player land map with a pre-built base:
// - the land AI type registry has a row for every company and upgrade the AI's own producers sell, a company's with its
//   members' categories (an upgrade's categories are whatever its data authors, often none);
// - the stock production plans (no freestore units), loaded against that registry, have a team that can field such a company
//   and meet the plan's required categories with it;
// - the mounted land AI runs with enough credits beside a human seat that gives no orders. Every buy and pad construction it
//   submits names a producer it owns and a type that producer offers its faction; the world refuses none; credits never go
//   negative; an upgrade is bought once; the landed population stays within the cap. Whether it buys at all is reported, not
//   required: a live land AI selects no plan until land targets, land movers and the land order verbs are in (WLAI-04/05,
//   WLAI-10..12, WLAI-27).
// Which map, factories, companies, upgrades and plans take part is read from the installed data; nothing is named here.
#include "../../src/script/foc/tactical_ai_internal.hpp"
#include "../../src/script/foc/ai_world.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_scripts.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/scene/scene.hpp"
#include "../support/check.hpp"
#include "../support/env.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace eawr;
namespace foc = script::foc;
namespace auth = script::authoritative;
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

struct Request {
    std::uint64_t tick{};
    sim::EntityId producer{};
    TypeId type{};
    bool pad{};
    std::uint64_t sequence{}; // the submitted command's sequence, which its accept or reject event carries
};

struct Outcome {
    std::vector<Request> requests;            // the AI's submitted buy and pad-build commands
    std::size_t accepted_buys{}, accepted_pads{}, rejected{};
    std::map<RejectReason, std::size_t> reasons;
    std::size_t foreign_producer{}, off_menu{}, unmatched{};
    std::map<TypeId, std::size_t> accepted_by_type;
    std::int64_t lowest_credits{};
    bool over_cap{};
    std::uint32_t peak_population{}, cap{};
    std::size_t landed{};
    std::vector<std::string> plan_lines;      // produce/buy plan events of the build goals
    std::vector<std::string> proposal_lines;  // proposal summaries of the build goals
    std::vector<std::string> script_errors;
};

std::string name_of(const Prepared& start, const TypeId type) {
    for (const auto* tables : {&start.tables, &start.inputs.pad_tables}) {
        for (const auto& row : tables->units)
            if (skirmish::type_id(row.id) == type) return row.id;
        for (const auto& row : tables->land_companies)
            if (skirmish::type_id(row.id) == type) return row.id;
    }
    return std::to_string(type);
}

bool build_goal(const std::string& text) {
    const auto upper = core::to_upper(text);
    for (const std::string_view key : {"BUILD", "PURCHASE", "UPGRADE", "TECH"})
        if (upper.find(key) != std::string::npos) return true;
    return false;
}

Outcome run(const Prepared& start, const vfs::Vfs& files, const PlayerId ai, const std::uint64_t ticks) {
    Outcome out;
    auto journal = std::make_shared<foc::AiJournal>();
    auto live = take(platform::live_land_ai(start.land, start.inputs, start.tables, files, {}, journal, true));
    expect(std::find(live.players.begin(), live.players.end(), ai) != live.players.end(), "the AI seat runs the land AI");
    auto session = take(live.scripts->wrap(take(TacticalSession::create(start.land.start.setup, start.land.content))));
    const auto* account = start.land.content.economy.player(ai);
    const auto faction = skirmish::faction_id(start.fixture.slots[ai - 1].faction);
    out.cap = account != nullptr ? account->population_cap : 0U;
    out.lowest_credits = start.land.start.match.credits.raw();
    const platform::ThreadWorkerAdapter executor(2);
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        auto stepped = take(session.step(executor));
        for (const auto& route : stepped.script_input) {
            const auto& command = route.command;
            if (command.verb != foc::verb_buy && command.verb != foc::verb_pad_build) continue;
            if (command.arguments.size() < 3) continue;
            const auto* issuer = std::get_if<script::numeric::LuaNumber>(&command.arguments[0].data);
            const auto* producer = std::get_if<auth::Handle>(&command.arguments[1].data);
            const auto* type = std::get_if<auth::Handle>(&command.arguments[2].data);
            if (issuer == nullptr || producer == nullptr || type == nullptr) continue;
            if (static_cast<std::int64_t>(*issuer) != static_cast<std::int64_t>(ai)) continue;
            Request request{stepped.world.snapshot->completed_tick(), producer->id, static_cast<TypeId>(type->id),
                command.verb == foc::verb_pad_build, route.submitted ? route.key.sequence : 0};
            out.requests.push_back(request);
            const auto unit = session.world().unit_state(request.producer);
            if (!unit || unit->owner != ai) ++out.foreign_producer;
            const auto* menu = unit ? start.land.content.economy.menu(unit->type_id, faction) : nullptr;
            if (menu == nullptr || menu->find(request.type) == nullptr) ++out.off_menu;
        }
        const auto& snapshot = *stepped.world.snapshot;
        for (const auto& event : snapshot.events()) {
            if (event.player != ai) continue;
            if (event.kind == EventKind::reinforcement_unloaded) ++out.landed;
            if (event.order != OrderKind::buy && event.order != OrderKind::pad_build) continue;
            if (event.kind == EventKind::order_accepted) {
                ++(event.order == OrderKind::buy ? out.accepted_buys : out.accepted_pads);
                // One producer can take several requests in one tick: each accept names its own command's sequence.
                const auto request = std::find_if(out.requests.rbegin(), out.requests.rend(), [&](const Request& row) {
                    return row.sequence == event.sequence && row.sequence != 0 && row.producer == event.unit
                        && row.pad == (event.order == OrderKind::pad_build);
                });
                if (request != out.requests.rend()) ++out.accepted_by_type[request->type];
                else ++out.unmatched;
            } else if (event.kind == EventKind::order_rejected) {
                ++out.rejected;
                ++out.reasons[event.reason];
            }
        }
        for (const auto& view : snapshot.economy()) {
            if (view.player != ai) continue;
            out.lowest_credits = std::min(out.lowest_credits, view.credits.raw());
            out.peak_population = std::max(out.peak_population, view.population);
            out.over_cap = out.over_cap || view.population > view.population_cap;
        }
        for (const auto& diagnostic : stepped.scripts.diagnostics)
            if (out.script_errors.size() < 20) out.script_errors.push_back(diagnostic.code + " " + diagnostic.message);
    }
    for (const auto& event : journal->plans) {
        if (event.player != ai || !build_goal(event.goal)) continue;
        if (out.plan_lines.size() < 60)
            out.plan_lines.push_back(std::to_string(event.tick) + " " + event.goal + " " + event.plan + " " + event.event + " "
                + event.detail);
    }
    for (const auto& [key, summary] : journal->proposals) {
        if (summary.player != ai || !build_goal(summary.goal)) continue;
        out.proposal_lines.push_back(summary.goal + " " + summary.event + " " + summary.reason + " x" + std::to_string(summary.count)
            + " first " + std::to_string(summary.first_tick));
    }
    return out;
}

int installed(const std::uint64_t ticks) {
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
    expect(lobby.size() >= 2, "the catalog has two playable lobby factions");
    if (lobby.size() < 2) return checks.finish();
    scene::VfsAssetCache cache(filesystem);

    const auto prepare = [&](const std::string& map_path, const std::string& ai_faction, const std::string& human_faction)
        -> std::unique_ptr<Prepared> {
        auto prepared = std::make_unique<Prepared>();
        auto& fixture = prepared->fixture;
        fixture.map = map_path; fixture.seed = 3211;
        fixture.slots = {{1, ai_faction, 0, false, {}}, {2, human_faction, 1, true, {}}};
        units::UnitTables empty;
        const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, empty));
        fixture.map_sha256 = discovered.common.map_sha256;
        fixture.match = discovered.common.match_defaults;
        fixture.match->pre_built_base = true;
        // Enough credits for several companies and a tech upgrade; the AI's own credit gates still apply.
        fixture.match->credits = sim::math::Fixed::from_integer(20000).value();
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

    std::string map_path;
    for (const auto& map : maps) {
        if (!map.unavailable.empty() || map.metadata.capacity != 2 || map.teams.size() < 2
            || map.teams[0].spawn_capacity.value_or(0) < 1 || map.teams[1].spawn_capacity.value_or(0) < 1) continue;
        map_path = map.path;
        break;
    }
    expect(!map_path.empty(), "a stock two-player land map exists");
    if (map_path.empty()) return checks.finish();
    std::cout << "map " << map_path << ", " << ticks << " ticks\n";

    std::size_t factions_buying = 0;
    for (std::size_t index = 0; index < lobby.size(); ++index) {
        const auto& faction = lobby[index];
        const auto prepared = prepare(map_path, faction, lobby[(index + 1) % lobby.size()]);
        if (!prepared) { std::cout << faction << ": no authored land forces\n"; continue; }
        // WLAI-41: the land AI sees what its own producers sell: every company and upgrade has a type row, a company with categories.
        {
            const auto setup = skirmish::land_ai_setup(prepared->land, prepared->inputs, prepared->tables);
            const auto own = skirmish::faction_id(faction);
            std::size_t offered = 0;
            std::set<TypeId> sold_companies;
            for (const auto& unit : prepared->land.start.setup.units) {
                if (unit.owner != 1) continue;
                const auto* menu = prepared->land.content.economy.menu(unit.type_id, own);
                if (menu == nullptr) continue;
                for (const auto& option : menu->options) {
                    if (option.kind != BuildKind::unit && option.kind != BuildKind::upgrade) continue;
                    ++offered;
                    if (option.kind == BuildKind::unit) sold_companies.insert(option.type);
                    const auto row = std::find_if(setup.content.types.begin(), setup.content.types.end(),
                        [&](const auto& type) { return type.type_id == option.type; });
                    const auto company = option.kind == BuildKind::unit;
                    expect(row != setup.content.types.end() && (!company || row->category_bits != 0),
                        faction + ": the land AI registry has " + name_of(*prepared, option.type)
                            + (company ? " with its members' categories" : ""));
                }
            }
            expect(offered > 0, faction + ": the AI's pre-built base sells companies or upgrades");

            auto goals = setup;
            if (const auto enabled = skirmish::enable_goal_system(filesystem, goals); !enabled)
                throw std::runtime_error(enabled.error().code + ": " + enabled.error().message);
            const auto modules = take(skirmish::ai_modules(filesystem, goals, true));
            auto host = std::make_shared<foc::detail::Host>();
            host->setup = std::move(goals);
            for (const auto& type : host->setup.content.types) {
                host->types.emplace(type.type_id, &type);
                host->types_by_name.emplace(type.name, &type);
            }
            for (const auto& player : host->setup.players) host->players.emplace(player.player, &player);
            host->view = std::make_shared<foc::detail::WorldView>();
            std::vector<std::string> notes;
            const auto catalog = take(foc::ai::load_ai_data(host->setup.xml, foc::tactical_ai_detail::converters(host)));
            const auto plans = take(foc::tactical_ai_detail::load_plans(host, catalog, modules, notes));
            std::set<std::string> fielding;
            for (const auto& plan : plans) {
                if (plan.allow_free_store) continue;
                for (const auto& force : plan.taskforces)
                    for (const auto& team : force.teams)
                        for (const auto type : team.types) {
                            if (!sold_companies.contains(type)) continue;
                            const auto row = host->types.find(type);
                            if (row == host->types.end()) continue;
                            const auto meets = plan.required_categories.empty()
                                || std::any_of(plan.required_categories.begin(), plan.required_categories.end(),
                                    [&](const std::uint64_t mask) { return (row->second->category_bits & mask) != 0; });
                            if (meets) fielding.insert(plan.name);
                        }
            }
            std::cout << faction << ": " << sold_companies.size() << " companies on its own menus; production plans fielding them:";
            for (const auto& name : fielding) std::cout << ' ' << name;
            std::cout << '\n';
            expect(!fielding.empty(),
                faction + ": a stock production plan can field a company the AI's own producers sell, with the plan's categories");
        }
        const auto result = run(*prepared, filesystem, 1, ticks);
        std::cout << "== " << faction << ": requests " << result.requests.size() << ", accepted buys " << result.accepted_buys
                  << ", accepted pad builds " << result.accepted_pads << ", rejected " << result.rejected << ", landed "
                  << result.landed << ", lowest credits " << result.lowest_credits / sim::math::Fixed::scale
                  << ", peak population " << result.peak_population << " / " << result.cap << '\n';
        for (const auto& [reason, count] : result.reasons) std::cout << "  rejected " << to_string(reason) << " x" << count << '\n';
        for (const auto& [type, count] : result.accepted_by_type)
            std::cout << "  bought " << name_of(*prepared, type) << " x" << count << '\n';
        for (const auto& line : result.proposal_lines) std::cout << "  proposal " << line << '\n';
        for (const auto& line : result.plan_lines) std::cout << "  plan " << line << '\n';
        for (const auto& line : result.script_errors) std::cout << "  script " << line << '\n';

        const auto label = faction + ": ";
        expect(result.unmatched == 0, label + "every accepted purchase matches the request it answers");
        expect(result.foreign_producer == 0, label + "every purchase names a producer the AI owns");
        expect(result.off_menu == 0, label + "every purchase is on its producer's menu for the AI's faction");
        expect(result.rejected == 0, label + "the world refuses none of the AI's purchases (credits, limits, prerequisites)");
        expect(result.lowest_credits >= 0, label + "the AI's credits never go negative");
        expect(!result.over_cap, label + "the AI's landed population stays within its cap");
        for (const auto& [type, count] : result.accepted_by_type) {
            const auto* upgrade = prepared->land.content.economy.upgrade(type);
            if (upgrade == nullptr) continue;
            expect(count == 1, label + "the upgrade " + name_of(*prepared, type) + " is bought once");
        }
        if (result.accepted_buys > 0) ++factions_buying;
    }
    std::cout << "factions whose land AI bought: " << factions_buying << " / " << lobby.size() << '\n';
    return checks.finish();
}
}

int main(int argc, char** argv) {
    try {
        std::uint64_t ticks = 5400; // three game minutes
        if (argc >= 3 && std::string_view(argv[2]).rfind("--ticks=", 0) == 0) ticks = std::stoull(std::string(argv[2]).substr(8));
        if (argc >= 2 && std::string_view(argv[1]) == "--installed") return installed(ticks);
        std::cout << "SKIPPED: the stock land AI purchase test needs --installed\n";
        return 77;
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
