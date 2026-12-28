// The name record of a save of the installed Equal Footing campaign, with the native AI and without it: every number the campaign's
// own state holds has the right name in the record, and the save loads to the same state with and without the record. The script
// text record of the same saves holds the scripts a mod brings and none of the original game.
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../../src/platform/galactic/save_names.hpp"
#include "../../src/platform/galactic/save_repository.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/checkpoint/save_file.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/script/program_identity.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace platform = eawr::platform;
namespace cp = eawr::campaign;
namespace ck = eawr::checkpoint;
namespace gc = eawr::sim::galactic;
using eawr::testing::result_diagnostic::take;
using Clock = std::chrono::steady_clock;

int failures{};
void expect(const bool condition, const std::string& message) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}
long long since(const Clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count();
}
const std::string campaign_name = "Sandbox_Equal_Footing_Underworld";

struct Installed {
    std::shared_ptr<const eawr::vfs::Vfs> files;
    eawr::data::LoadResult loaded;
    eawr::data::galactic::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::CampaignSetupOptions setup;
    gc::SeatId human{};

    static std::shared_ptr<const eawr::vfs::Vfs> mount(const std::filesystem::path& game, const std::filesystem::path& mod = {}) {
        std::vector<eawr::vfs::MountSpec> mounts;
        if (!mod.empty()) mounts.push_back(take(eawr::vfs::resolve_manifest_mount("mod:test", mod)).mount);
        for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
            mounts.push_back(take(eawr::vfs::resolve_manifest_mount(id, game / folder / "Data")).mount);
        return std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    }
    explicit Installed(const std::filesystem::path& game)
        : files(mount(game)), loaded(take(eawr::data::load_catalog(*files, eawr::data::Profile::foc))),
          data(take(eawr::data::galactic::load_galactic_data(*files, loaded.catalog))),
          types(eawr::units::galactic_type_table(loaded.catalog)) {
        const auto* source = data.campaign(campaign_name);
        if (!source) throw std::runtime_error("installed campaign missing: " + campaign_name);
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(setup.players.size() + 1);
            const bool local = faction.name == source->starting_active_player;
            setup.players.push_back({{id, id, 0}, faction.name, true});
            setup.seats.push_back({gc::SeatId{id}, id, local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
            if (local) { setup.solo_reference_human = id; human = {id}; }
        }
        std::vector<std::string> names;
        for (const auto& type : types.types) names.push_back(type.name);
        std::sort(names.begin(), names.end());
        for (const auto& name : names) setup.types.push_back({setup.types.size() + 1, name});
    }
};

// Every number of the campaign's setup against the record.
void check_numbers(const ck::NameRecord& record, const cp::CampaignSetupPlan& plan, const gc::GalacticSetup& setup, const std::string& label) {
    std::map<gc::TypeId, const ck::NamedType*> types;
    for (const auto& row : record.types) types.emplace(row.type, &row);
    std::map<gc::PlanetId, std::string> planets;
    for (const auto& row : record.planets) planets.emplace(row.id, row.name);
    std::map<std::tuple<std::string, cp::NumberedAbilityKind, std::uint64_t>, std::string> abilities;
    for (const auto& row : record.abilities) abilities.emplace(std::tuple{row.type, row.kind, row.number}, row.name);

    std::size_t wrong{}, blank{};
    for (const auto& binding : plan.type_bindings()) {
        const auto at = types.find(binding.id);
        if (at == types.end() || at->second->name != binding.original_type || at->second->use != ck::NamedTypeUse::placed) ++wrong;
        else if (at->second->object_class.empty() || at->second->fingerprint == ck::TypeFingerprint{}) ++blank;
    }
    expect(wrong == 0, label + ": every bound type has its name (" + std::to_string(wrong) + " wrong)");
    expect(blank == 0, label + ": every bound type has a class and a fingerprint (" + std::to_string(blank) + " without)");
    expect(planets.size() == setup.planets.size() && record.routes.size() == setup.routes.size()
        && record.factions.size() == setup.players.size(), label + ": every planet, route and faction has a row");

    const auto type_name = [&](const gc::TypeId type) { const auto at = types.find(type); return at == types.end() ? std::string{} : at->second->name; };
    expect(setup.control && setup.census && setup.income && setup.observer, label + ": the campaign has the state the numbers are in");
    if (!setup.control || !setup.census || !setup.income || !setup.observer) return;
    for (const auto& planet : setup.control->planets) {
        const auto at = types.find(planet.type);
        expect(at != types.end() && at->second->use == ck::NamedTypeUse::planet && at->second->name == planets[planet.planet],
            label + ": the type number of planet " + planets[planet.planet] + " has the planet's name");
    }
    std::size_t objects{};
    for (const auto& object : setup.census->objects) for (const auto type : {object.original_type, object.current_type})
        if (type != 0) { ++objects; expect(types.contains(type), label + ": object type " + std::to_string(type) + " has a name"); }
    std::size_t control{}, income{}, spies{};
    for (const auto& type : setup.control->ability_types) for (std::size_t i = 0; i < type.abilities.size(); ++i, ++control)
        expect(abilities.contains({type_name(type.type), cp::NumberedAbilityKind::control, i}), label + ": control ability of " + type_name(type.type));
    for (const auto& type : setup.income->types) {
        const auto check = [&](const std::uint32_t position) {
            ++income;
            expect(abilities.contains({type_name(type.type), cp::NumberedAbilityKind::income, position}), label + ": income block of " + type_name(type.type));
        };
        if (type.mining) check(type.mining_ability);
        for (const auto& row : type.more_mining) check(row.ability);
    }
    for (const auto& spy : setup.observer->planet_spies) {
        ++spies;
        expect(abilities.contains({planets[spy.planet], cp::NumberedAbilityKind::spy, spy.ability}), label + ": spy of planet " + planets[spy.planet]);
    }
    if (setup.ability_host) for (const auto& profile : setup.ability_host->profiles) {
        for (const auto& spy : profile.auto_spies) {
            ++spies;
            expect(abilities.contains({type_name(profile.type), cp::NumberedAbilityKind::spy, spy.identity}), label + ": automatic spy of " + type_name(profile.type));
        }
        if (profile.spy) {
            ++spies;
            const auto at = abilities.find({type_name(profile.type), cp::NumberedAbilityKind::spy, profile.spy->identity});
            expect(at != abilities.end() && eawr::core::iequals(at->second, profile.spy->name), label + ": ground spy of " + type_name(profile.type));
        }
    }
    expect(objects != 0 && income != 0 && spies != 0, label + ": the campaign uses numbered objects, income blocks and spies");
    std::cout << "NUMBERS " << label << " types=" << record.types.size() << " planets=" << planets.size() << " routes=" << record.routes.size()
        << " factions=" << record.factions.size() << " abilities=" << record.abilities.size() << " scripts=" << record.scripts.size()
        << " checked: object types=" << objects << " control=" << control << " income=" << income << " spies=" << spies << std::endl;
}

// A small script mod over the installed game: a new script, a changed one, an unchanged copy and a patched original.
const std::string library = "data/scripts/library/";
std::shared_ptr<const eawr::vfs::Vfs> mount_script_mod(const Installed& installed, const std::filesystem::path& game, const std::filesystem::path& mod) {
    std::filesystem::remove_all(mod); // this test's own scratch folder
    const auto write = [&](const std::string& path, const std::string& text) {
        std::filesystem::create_directories((mod / path).parent_path());
        std::ofstream(mod / path, std::ios::binary) << text;
    };
    const auto stock = [&](const std::string& name) { return take(eawr::script::read_script(*installed.files, library + name)).bytes(); };
    write("Scripts/Library/EAWR_Test_New.lua", "function EAWR_Test_New() return 1 end\n");
    write("Scripts/Library/PGStateMachine.lua", stock("pgstatemachine.lua") + "\nEAWR_Test_Changed = 1\n");
    write("Scripts/Library/PGBase.lua", stock("pgbase.lua"));
    write("EAWR/Patches/test.eawpatch", "<patch><file path=\"Scripts/Library/PGStoryMode.lua\"><append adds=\"EAWR_Test_Patched\">"
        "function EAWR_Test_Patched() end</append></file></patch>");
    return Installed::mount(game, mod);
}

// Every story and object script of the campaign, with a text exactly for `mod_scripts`.
void check_texts(const ck::ScriptTextRecord& texts, const ck::NameRecord& names, const std::vector<std::string>& mod_scripts, const std::string& label) {
    std::size_t hosted{};
    for (const auto& row : names.scripts) if ((row.hosts & ~ck::script_host_ai) != 0) ++hosted;
    expect(texts.scripts.size() == hosted, label + ": every story and object script has a row");
    std::vector<std::string> stored;
    for (const auto& row : texts.scripts) {
        const auto at = std::find_if(names.scripts.begin(), names.scripts.end(), [&](const auto& name) { return name.path == row.path; });
        expect(at != names.scripts.end() && at->program == row.program && (at->hosts & ~ck::script_host_ai) == row.hosts, label + ": " + row.path + " is the script that runs");
        if (!row.text) { expect(row.origin == ck::ScriptTextOrigin::original_game, label + ": " + row.path + " is the original game's"); continue; }
        stored.push_back(row.path);
        expect(eawr::script::program_digest(*row.text) == row.program, label + ": the text of " + row.path + " is the program that runs");
    }
    expect(stored == mod_scripts, label + ": " + std::to_string(stored.size()) + " texts stored, expected " + std::to_string(mod_scripts.size()));
}

ck::NameRecord run(const Installed& installed, const std::string& directory, const bool native_ai,
    const std::shared_ptr<const eawr::vfs::Vfs>& modded = {}) {
    const std::string label = modded ? "script-mod" : native_ai ? "with-ai" : "without-ai";
    const std::vector<std::string> mod_scripts = modded
        ? std::vector<std::string>{library + "eawr_test_new.lua", library + "pgstatemachine.lua", library + "pgstorymode.lua"} : std::vector<std::string>{};
    auto options = installed.setup; options.seed = 11433;
    auto from = Clock::now();
    auto prepared = take(platform::PreparedLiveCampaign::create(modded ? modded : installed.files, installed.loaded.catalog, installed.data, installed.types,
        campaign_name, options, "Normal_Default", native_ai));
    const auto prepare_ms = since(from);
    const auto plan = prepared->plan();
    const auto setup = prepared->layout();
    const auto names = prepared->services()->save_names;
    expect(names != nullptr, label + ": a prepared campaign has its names");
    if (!names) return {};
    from = Clock::now();
    const auto section = names->section();
    const auto first_ms = since(from);
    expect(section != nullptr, label + ": the record can be made: no number has two names");
    if (!section) return {};
    expect(names->section() == section, label + ": the record is made once");
    const auto texts = names->script_texts();
    expect(texts != nullptr, label + ": the script text record can be made");
    if (!texts) return {};

    platform::LiveGameSession::Options live_options;
    live_options.workers = 4; live_options.pacing = platform::LiveGameSession::Pacing::driven; live_options.saves.directory = directory;
    auto live = take(platform::LiveGameSession::start(std::move(prepared), live_options));
    platform::LiveSaveRequest request; request.seat = installed.human; request.name = label;
    const auto token = live->request_save(request);
    eawr::sim::EntityId answered{};
    if (!platform::advance_unattended(*live, 2, std::chrono::minutes(5), answered).reached || !live->wait_save(token, std::chrono::minutes(5)))
        throw std::runtime_error(label + ": the campaign did not save");
    const auto saved = take(ck::parse_checkpoint(take(platform::save_detail::read(directory, label))));
    const auto read = take(ck::inspect_name_record(saved));
    expect(read.has_value(), label + ": the save on disk carries the record");
    if (read) check_numbers(*read, plan, setup, label);
    const auto saved_texts = take(ck::inspect_script_text_record(saved));
    expect(saved_texts.has_value(), label + ": the save on disk carries the script texts");
    if (saved_texts) expect(!native_ai || !saved_texts->scripts.empty(), label + ": the campaign runs story scripts");
    if (read && saved_texts) check_texts(*saved_texts, *read, mod_scripts, label);
    // New reader, old save.
    auto old = saved; std::erase_if(old.sections, [](const auto& row) { return row.id == static_cast<std::uint16_t>(ck::SectionId::name_record)
        || row.id == static_cast<std::uint16_t>(ck::SectionId::script_text_record); });
    const auto file = [&](const ck::Checkpoint& value) { return take(ck::write_save_file(value)); };
    take(platform::save_detail::write(directory, label + "-old", file(old), true));
    expect(take(live->prepare_load(label, false))->state_sha256() == take(live->prepare_load(label + "-old", false))->state_sha256(),
        label + ": the save loads to the same state with and without the records");
    std::cout << "SIZE " << label << " record=" << section->bytes.size() << " script_texts=" << texts->bytes.size() << " save=" << file(saved).size() << " without=" << file(old).size()
        << " prepare_ms=" << prepare_ms << " records_ms=" << first_ms << std::endl;
    live->stop();
    return read.value_or(ck::NameRecord{});
}
} // namespace

int main() {
    try {
        const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        if (!root) { std::cout << "SKIPPED: the save name record test requires EAWR_EAW_GAME_ROOT\n"; return 77; }
        const std::string directory = "save-names-stock-saves"; // under the test working directory
        std::filesystem::remove_all(directory);
        const Installed installed{std::filesystem::path(*root)};
        const auto with_ai = run(installed, directory, true);
        const auto without_ai = run(installed, directory, false);
        (void)run(installed, directory, true, mount_script_mod(installed, std::filesystem::path(*root), "save-names-stock-mod"));
        expect(!with_ai.scripts.empty() && std::any_of(with_ai.scripts.begin(), with_ai.scripts.end(),
            [](const auto& row) { return (row.hosts & ck::script_host_ai) != 0; }), "the AI campaign lists its AI scripts");
        std::map<gc::TypeId, const ck::NamedType*> plain;
        for (const auto& row : without_ai.types) plain.emplace(row.type, &row);
        for (const auto& row : with_ai.types) if (const auto at = plain.find(row.type); at != plain.end() && row.use != ck::NamedTypeUse::unused)
            expect(*at->second == row, "type " + row.name + " has the same row with and without the AI");
        if (failures) { std::cerr << failures << " failures\n"; return 1; }
        std::cout << "save name record: ok\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
