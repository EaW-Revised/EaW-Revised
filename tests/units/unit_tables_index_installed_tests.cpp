// Installed-data name-index checks: every link and find() of a loaded table against the linear-scan reference, and one
// report line (counts, notes digest, content identity) that a build without the index prints identically. Arms: the default
// unit load of stock FoC or of the Remake chain, and the GC Start shape (the shared load of a prepared campaign's types).

#include "../support/env.hpp"
#include "unit_tables_support.hpp"
#include "unit_tables_index_reference.hpp"

#include "eawr/campaign/ai_selection_content.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/units/script_type_names.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace unit_tables_test_support {
using namespace unit_tables_index_reference;
namespace {

struct Installed {
    std::vector<eawr::vfs::MountSpec> specs;
    eawr::data::Profile profile{eawr::data::Profile::foc};
};

// 0 = mounted; 77 = skip; 1 = failure.
int mount_installed(const bool mod, Installed& out) {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    if (mod) {
        const auto mount = eawr::testing::remake_mount();
        if (!mount) { std::cout << "SKIP: Remake chain not configured\n"; return 77; }
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(mount->mod_root));
        for (const auto& [name, folder] : roots) {
            if (!std::filesystem::is_directory(folder)) { std::cout << "SKIP: Remake layer not installed: " << name << '\n'; return 77; }
        }
        roots.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) { std::cerr << eawr::core::format_diagnostic(chain.error()) << '\n'; return 1; }
        for (auto& layer : chain.value()) out.specs.push_back(std::move(layer.mount));
        out.profile = eawr::data::Profile::remake;
        return 0;
    }
    for (const auto& [id, folder] : {std::pair{std::string("expansion"), std::string("corruption")},
                                     std::pair{std::string("base"), std::string("GameData")}}) {
        auto manifest = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        if (!manifest) { std::cerr << eawr::core::format_diagnostic(manifest.error()) << '\n'; return 1; }
        out.specs.push_back(std::move(manifest).value().mount);
    }
    return 0;
}

} // namespace

int unit_name_index_installed(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << eawr::core::format_diagnostic(tables.error()) << '\n'; return 1; }
    expect(tables.value().units.size() > 12, "the installed load produced more than the pinned fleet");
    report_tables(tables.value(), mod ? "remake chain" : "stock");
    compare_decode_threads(input, mod ? "remake chain" : "stock");
    return failures == 0 ? 0 : 1;
}

// SSU-09 on installed data: the default (pinned) load with and without the script-named types. Reports how many types the
// scripts add, the scan and load wall time (report only, never asserted), and the process private-memory growth of
// holding the extra types; checks that the closure keeps its order and that two loads agree.
int unit_script_named_installed(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    const auto private_bytes = []() -> long long {
#ifdef _WIN32
        PROCESS_MEMORY_COUNTERS_EX counters{};
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
            return static_cast<long long>(counters.PrivateUsage);
#endif
        return -1;
    };
    const auto load = [&](const bool scripts, double& ms, const eawr::units::ScriptTypeNames* scanned = nullptr) {
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog;
        input.filesystem = &filesystem.value();
        input.model = cache.access().model;
        input.script_named_types = scripts;
        input.scanned_script_names = scanned;
        const auto start = std::chrono::steady_clock::now();
        auto tables = eawr::units::load_unit_tables(input);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return tables;
    };
    double plain_ms{}, full_ms{}, again_ms{};
    auto plain = load(false, plain_ms); // also warms the model cache for the closure
    if (!plain) { std::cerr << eawr::core::format_diagnostic(plain.error()) << '\n'; return 1; }
    const auto memory_before = private_bytes();
    auto full = load(true, full_ms);
    if (!full) { std::cerr << eawr::core::format_diagnostic(full.error()) << '\n'; return 1; }
    const auto memory_after = private_bytes();
    auto again = load(true, again_ms);
    if (!again) { std::cerr << eawr::core::format_diagnostic(again.error()) << '\n'; return 1; }
    const auto scan_start = std::chrono::steady_clock::now();
    auto scan = eawr::units::script_type_names(filesystem.value());
    const auto scan_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - scan_start).count();
    if (!scan) { std::cerr << eawr::core::format_diagnostic(scan.error()) << '\n'; return 1; }
    // #9138: the same load with the candidate names left out, so the report shows what the candidates add.
    auto literal_only_scan = scan.value();
    literal_only_scan.candidates.clear();
    // Both arms are warm (the loads above), the order alternates each round, and the report is the median of five rounds.
    std::vector<double> literal_runs, candidate_runs;
    std::optional<eawr::units::UnitTables> literal_only;
    for (int round = 0; round < 5; ++round) {
        double literal_run{}, candidate_run{};
        for (const bool literal_first : {round % 2 == 0, round % 2 != 0}) {
            if (literal_first) {
                auto loaded = load(true, literal_run, &literal_only_scan);
                if (!loaded) { std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n'; return 1; }
                if (!literal_only) literal_only = std::move(loaded).value();
            } else {
                auto loaded = load(true, candidate_run, &scan.value());
                if (!loaded) { std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n'; return 1; }
            }
        }
        literal_runs.push_back(literal_run);
        candidate_runs.push_back(candidate_run);
    }
    const auto median = [](std::vector<double> runs) {
        std::sort(runs.begin(), runs.end());
        return runs[runs.size() / 2];
    };
    const double literal_ms = median(literal_runs), candidates_ms = median(candidate_runs);
    const auto& p = plain.value();
    const auto& f = full.value();
    expect(f.units.size() >= p.units.size() && std::equal(p.units.begin(), p.units.end(), f.units.begin(),
        [](const auto& a, const auto& b) { return a.id == b.id; }), "SSU-09: the installed closure keeps its order");
    expect(eawr::units::content_identity(f) == eawr::units::content_identity(again.value()),
        "SSU-09: two installed loads with script-named types agree");
    for (const auto& id : f.script_named) expect(p.find(id) == nullptr, "SSU-09: a lookup-only type was not in the closure");
    expect(f.units.size() >= (*literal_only).units.size(), "#9138: the candidates only add types");
    std::cout << "candidate names (#9138): types " << (*literal_only).units.size() << " -> " << f.units.size()
              << ", lookup-only " << (*literal_only).script_named.size() << " -> " << f.script_named.size()
              << ", projectiles " << (*literal_only).projectiles.size() << " -> " << f.projectiles.size() << ", load ms "
              << literal_ms << " (literal names only) vs " << candidates_ms << " (with candidates), median of 5 warm rounds, alternating order, same scan handed over\n";
    for (const auto& id : f.script_named)
        if (std::find((*literal_only).script_named.begin(), (*literal_only).script_named.end(), id) == (*literal_only).script_named.end())
            std::cout << "  candidate-added: " << id << '\n';
    for (const auto& note : f.notes)
        if (note.owner == "Data/Scripts" && note.field == "Find_Object_Type")
            std::cout << "note: " << note.value << " types; " << note.reason << '\n';
    std::cout << "script-named types " << (mod ? "remake chain" : "stock") << ": lua files " << scan.value().files
              << " (" << scan.value().bytes << " bytes, " << scan.value().compiled_files << " compiled), literal names "
              << scan.value().names.size() << ", literal calls " << scan.value().literal_calls << ", other calls "
              << scan.value().other_calls << ", candidate names " << scan.value().candidates.size() << " from "
              << scan.value().candidate_chunks << " chunks (#9138); closure units " << p.units.size() << ", with scripts " << f.units.size()
              << ", lookup-only " << f.script_named.size() << ", projectiles " << p.projectiles.size() << " -> "
              << f.projectiles.size() << "; scan ms " << scan_ms << ", load ms " << plain_ms << " (plain, cold) / "
              << full_ms << " (with scripts) / " << again_ms << " (again); private bytes growth "
              << (memory_before < 0 ? -1 : memory_after - memory_before) << '\n';
    for (const auto& id : f.script_named) std::cout << "  lookup-only: " << id << '\n';
    return failures == 0 ? 0 : 1;
}

int unit_ability_lists_installed(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    input.types = {"Y_Wing_Squadron_Container"};
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << eawr::core::format_diagnostic(tables.error()) << '\n'; return 1; }
    const auto* unit = tables.value().find("Y_Wing_Squadron_Container");
    expect(unit != nullptr, "WABL-01: installed team container loads");
    if (!unit) return 1;
    if (mod) {
        expect(unit->production.combat_bonuses.size() == 1
            && unit->production.combat_bonuses.front().name == "Black_Squadron_Vader_Combat_Bonus",
            "WABL-02: Remake childless marked container preserves its inherited combat bonus");
    } else {
        expect(unit->abilities.size() == 1 && unit->abilities.front().type == "ION_CANNON_SHOT",
            "WABL-01: stock list dispatch retains the authored ion-shot button");
        expect(unit->special_abilities.size() == 1
            && unit->special_abilities.front().name == "Y_Wing_Container_Ion_Cannon_Shot",
            "WABL-02: stock variant list replaces the base handler list");
    }
    std::cout << "ability-list installed contract: " << (mod ? "remake" : "stock")
              << " buttons " << unit->abilities.size() << " handlers " << unit->special_abilities.size()
              << " combat bonuses " << unit->production.combat_bonuses.size() << '\n';
    return failures == 0 ? 0 : 1;
}

// GC Start shape: the unit-table load a prepared campaign shares between its preparation steps (the same types and LoadInput
// as the live game session), for the stock Sandbox campaign or the Remake chain.
int unit_name_index_gc_start(const bool mod) {
    namespace cp = eawr::campaign;
    namespace gc = eawr::sim::galactic;
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto loaded = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!loaded) { std::cerr << eawr::core::format_diagnostic(loaded.error()) << '\n'; return 1; }
    auto data = eawr::data::galactic::load_galactic_data(filesystem.value(), loaded.value().catalog);
    if (!data) { std::cerr << eawr::core::format_diagnostic(data.error()) << '\n'; return 1; }
    const auto types = eawr::units::galactic_type_table(loaded.value().catalog);
    cp::CampaignSetupOptions options;
    options.seed = 42;
    for (const auto& faction : data.value().factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == "Rebel";
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false))
            options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    auto planned = cp::plan_live_campaign_setup(filesystem.value(), data.value(), types, "Sandbox_Equal_Footing_Empire",
        options, "Normal_Default");
    if (!planned) {
        std::cout << "SKIP: the Sandbox campaign does not plan on these layers: " << planned.error().message << '\n';
        return 77;
    }
    auto shared = cp::prepare_shared_unit_tables(filesystem.value(), loaded.value().catalog, planned.value());
    if (!shared) { std::cerr << eawr::core::format_diagnostic(shared.error()) << '\n'; return 1; }
    expect(shared.value()->tables().units.size() > 12, "the shared GC Start load holds the campaign's types");
    report_tables(shared.value()->tables(), mod ? "gc start remake chain" : "gc start stock");
    return failures == 0 ? 0 : 1;
}

} // namespace unit_tables_test_support
