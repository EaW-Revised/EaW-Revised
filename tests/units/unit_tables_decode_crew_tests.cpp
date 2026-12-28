// Unit types decoded side by side give the tables of decoding them one after the other: rows, indices, notes, unresolved
// rows and input files. The synthetic load makes types share models, broken models, priority sets, projectiles and
// follow-up types, so every list the types write together depends on the order they are committed in. The caller's model
// lookup sees one serial load: the same models, in the same order, on the loading thread. So does whoever waits for a
// failure: what ends the load is what ends a serial one.

#include "unit_tables_support.hpp"

#include "../../src/units/unit_tables_decode.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace unit_tables_test_support {
namespace {

constexpr int crew_types = 150;
constexpr int crew_turrets = 20;

std::string crew_units() {
    auto xml = units_xml("3600", "Unit_Select_Test");
    std::string added;
    // The order below is chosen so that the first type to ask for a broken model, a priority set or a projectile differs per list.
    const std::array<std::string_view, 4> sets{"Fighter", "FRIGATE", "frigate", "Unused"};
    const std::array<std::string_view, 3> shots{"Proj_Test_Small", "Proj_Test_Turbo", "Proj_Test_Generic"};
    for (int index = 0; index < crew_types; ++index) {
        const auto number = std::to_string(index);
        added += "<SpaceUnit Name=\"Crew_" + number + "\"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>"
            "<Tactical_Health>" + std::to_string(100 + index) + "</Tactical_Health>"
            "<Targeting_Priority_Set>" + std::string(sets[static_cast<std::size_t>(index * 7 % 4)]) + "</Targeting_Priority_Set>"
            "<Death_Projectiles>" + std::string(shots[static_cast<std::size_t>(index * 5 % 3)]) + "</Death_Projectiles>";
        // Models of its own, and a turret model that types share across the queue.
        if (index % 3 == 0) added += "<Space_Model_Name>Crew_Body_" + number + ".alo</Space_Model_Name><HardPoints>HP_Crew_"
            + std::to_string(index * 7 % crew_turrets) + " HP_Test_Engine</HardPoints>";
        if (index % 3 == 1) added += "<Space_Model_Name>Crew_Missing_" + std::to_string(index % 5) + ".alo</Space_Model_Name>";
        if (index % 4 == 2) added += "<Next_Level_Base>Crew_Next_" + std::to_string(index / 8) + "</Next_Level_Base>";
        if (index % 6 == 5) added += "<SpaceBehavior>TACTICAL_UNDER_CONSTRUCTION</SpaceBehavior>"
            "<Tactical_Buildable_Constructed>Crew_Built_" + std::to_string(index / 12) + "</Tactical_Buildable_Constructed>";
        if (index % 11 == 3) added += "<Max_Speed>fast</Max_Speed>";
        added += "</SpaceUnit>\n";
    }
    for (const std::string_view row : {std::string_view{"0\"><Space_Model_Name>Crew_Front_X"}, std::string_view{"1\"><Space_Model_Name>Crew_Front_Y"},
             std::string_view{"2\"><Space_Model_Name>Crew_Front_X"}})
        added += "<SpaceUnit Name=\"Crew_Front_" + std::string(row) + ".alo</Space_Model_Name>"
            "<Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type></SpaceUnit>\n";
    for (int index = 0; index < crew_types / 8 + 1; ++index)
        for (const std::string_view name : {std::string_view{"Crew_Next_"}, std::string_view{"Crew_Built_"}})
            added += "<SpaceUnit Name=\"" + std::string(name) + std::to_string(index)
                + "\"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>"
                  "<Space_Model_Name>Crew_Missing_" + std::to_string(index % 7) + ".alo</Space_Model_Name></SpaceUnit>\n";
    xml.insert(xml.rfind("</Objects>"), added);
    return xml;
}

std::string crew_hardpoints() {
    std::string xml(hardpoints_xml);
    const auto first = xml.find("<HardPoint Name=\"HP_Test_Laser\">");
    const auto last = xml.find("<HardPoint Name=\"HP_Test_Engine\">");
    const auto laser = xml.substr(first, last - first);
    std::string added;
    for (int index = 0; index < crew_turrets; ++index) {
        auto row = laser;
        const auto put = [&](const std::string_view from, const std::string& to) { row.replace(row.find(from), from.size(), to); };
        put("HP_Test_Laser", "HP_Crew_" + std::to_string(index));
        put("Test_Turret.alo", "Crew_Turret_" + std::to_string(index) + ".alo");
        added += row;
    }
    xml.insert(last, added);
    // A malformed Health on a hardpoint every type carries: one recovered row per type.
    constexpr std::string_view health = "<Health>170.0</Health>";
    expect(xml.find(health) != std::string::npos, "the fixture's engine hardpoint authors its Health");
    xml.replace(xml.find(health), health.size(), "<Health>170.0x</Health>");
    return xml;
}

// A call of the caller's model lookup or, with a trailing `+`, of its model_taken hook.
struct Calls final {
    std::vector<std::string> rows;
    std::thread::id loading{std::this_thread::get_id()};
    bool elsewhere{};
    void add(std::string row) {
        elsewhere = elsewhere || std::this_thread::get_id() != loading;
        rows.push_back(std::move(row));
    }
};

// Loads and says how it ended: "tables", "cancelled" (or another refusal), or the text of what was thrown.
std::string outcome(const eawr::units::LoadInput& input) {
    try {
        const auto tables = eawr::units::load_unit_tables(input);
        return tables ? "tables" : "refused: " + tables.error().message;
    } catch (const std::exception& error) {
        return error.what();
    }
}

void fail_second_start(const eawr::units::unit_tables_detail::CrewStep step, const unsigned helper) {
    if (step == eawr::units::unit_tables_detail::CrewStep::start && helper == 1) throw std::bad_alloc();
}
void fail_every_start(const eawr::units::unit_tables_detail::CrewStep step, unsigned) {
    if (step == eawr::units::unit_tables_detail::CrewStep::start) throw std::bad_alloc();
}
void fail_every_merge(const eawr::units::unit_tables_detail::CrewStep step, unsigned) {
    if (step == eawr::units::unit_tables_detail::CrewStep::merge) throw std::bad_alloc();
}
struct StepHook final {
    explicit StepHook(void (*hook)(eawr::units::unit_tables_detail::CrewStep, unsigned)) {
        eawr::units::unit_tables_detail::crew_step_hook = hook;
    }
    ~StepHook() { eawr::units::unit_tables_detail::crew_step_hook = nullptr; }
    StepHook(const StepHook&) = delete;
    StepHook& operator=(const StepHook&) = delete;
};

} // namespace

void decode_crew_contracts() {
    TempTree tree;
    write_fixture(tree.root, crew_units());
    write(tree.root / "XML" / "eawr_hardpoints.xml", crew_hardpoints());
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the decode crew fixture mounts");
    if (!mounted) return;
    auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "the decode crew catalog loads");
    if (!catalog) return;

    auto assets = models(-40.0F);
    const auto clone = [&](const std::string& from, const std::string& to) {
        auto copy = assets.at("data/art/models/" + from + ".alo");
        copy.source.logical_path = "data/art/models/" + to + ".alo";
        assets.emplace(copy.source.logical_path, copy);
    };
    for (int index = 0; index < crew_types; index += 3) clone("test_frigate", "crew_body_" + std::to_string(index));
    for (int index = 0; index < crew_turrets; ++index) clone("test_turret", "crew_turret_" + std::to_string(index));
    const auto find = [&](const std::string_view path) -> const eawr::assets::Model* {
        const auto found = assets.find(std::string(path));
        return found == assets.end() ? nullptr : &found->second;
    };
    Calls calls;
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &mounted.value();
    input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
        calls.add(std::string(path));
        std::this_thread::yield();
        return find(path);
    };
    input.model_taken = [&](const std::string& path) { calls.add(path + "+"); };
    input.types = {"Skirmish_Test_Base", "Test_Squadron"};
    for (int index = 0; index < crew_types; ++index) input.types.push_back("Crew_" + std::to_string(index));

    input.decode_threads = 1;
    auto serial = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(serial), "the serial load succeeds");
    if (!serial) return;
    const auto serial_calls = calls.rows;
    expect(serial_calls.size() > 2 * static_cast<std::size_t>(crew_types / 3 + crew_turrets), "the types ask for bodies and turrets");
    const auto& expected = serial.value();
    expect(expected.units.size() > static_cast<std::size_t>(crew_types) + 20, "the load follows production and construction");
    expect(expected.hardpoint_health_defaults.size() > static_cast<std::size_t>(crew_types), "every type reports its recovered hardpoint");
    expect(expected.projectiles.size() == 3 && expected.priority_sets.size() == 3, "the types share projectiles and priority sets");
    std::map<std::string, int> broken;
    for (const auto& row : expected.unresolved) if (row.field == "model") ++broken[row.value];
    expect(broken.size() == 7 && std::all_of(broken.begin(), broken.end(), [](const auto& row) { return row.second == 1; }),
        "a broken model is reported once, by the first type that asks");

    for (const unsigned threads : {2U, 3U, 8U}) {
        for (int round = 0; round < 4; ++round) {
            calls.rows.clear();
            input.decode_threads = threads;
            auto side_by_side = eawr::units::load_unit_tables(input);
            expect(static_cast<bool>(side_by_side), "the load with several threads succeeds");
            if (!side_by_side) return;
            const auto& got = side_by_side.value();
            expect(got.unresolved == expected.unresolved, "several threads keep the unresolved rows and their order");
            expect(got.notes == expected.notes, "several threads keep the notes and their order");
            expect(got.inputs == expected.inputs, "several threads keep the input files");
            expect(got == expected, "several threads give the serial tables");
            expect(eawr::units::content_identity(got) == eawr::units::content_identity(expected), "the content identity is equal");
            expect(calls.rows == serial_calls, "several threads ask for the same models in the order of a serial load");
        }
    }
    expect(!calls.elsewhere, "only the loading thread calls the model lookup and its taken hook");

    // A helper that cannot be started: the ones that run, or none, give the same tables.
    input.decode_threads = 3;
    for (auto* const hook : {&fail_second_start, &fail_every_start}) {
        const StepHook failing(hook);
        calls.rows.clear();
        const auto got = eawr::units::load_unit_tables(input);
        expect(got && got.value() == expected && calls.rows == serial_calls, "a helper that cannot be started changes nothing");
    }

    // `ends` loads with one thread and with several: the same end after the same lookups.
    const auto ends = [&](const std::string_view expected_end, const std::string& what, const auto& prepare) {
        std::vector<std::string> first;
        for (const unsigned threads : {1U, 2U, 3U, 8U}) {
            for (int round = 0; round < (threads == 1 ? 1 : 8); ++round) {
                auto failing = input;
                failing.decode_threads = threads;
                std::atomic<bool> cancel{false};
                failing.cancel = &cancel;
                calls.rows.clear();
                prepare(failing, cancel);
                const auto end = outcome(failing);
                expect(end.find(expected_end) != std::string::npos, what + ": ended with '" + end + "' on " + std::to_string(threads) + " threads");
                if (threads == 1) first = calls.rows;
                expect(calls.rows == first, what + ": the lookups are those of a serial load on " + std::to_string(threads) + " threads");
            }
        }
    };
    // Rows 0 and 2 share model X, row 1 has Y. X throws the first time only, Y always: X's error is the first in the queue.
    const auto with_front = [&](eawr::units::LoadInput& load) { load.types.insert(load.types.begin(), {"Crew_Front_0", "Crew_Front_1", "Crew_Front_2"}); };
    ends("model X failed", "a lookup that fails once", [&](eawr::units::LoadInput& load, std::atomic<bool>&) {
        with_front(load);
        load.model = [&, thrown = false](const std::string_view path) mutable -> const eawr::assets::Model* {
            calls.add(std::string(path));
            if (path.find("crew_front_x") != std::string_view::npos && !std::exchange(thrown, true)) throw std::runtime_error("model X failed");
            if (path.find("crew_front_y") != std::string_view::npos) throw std::runtime_error("model Y failed");
            return find(path);
        };
    });
    // Deep in a batch, with types before and after it at work.
    ends("model lookup failed", "a lookup that fails", [&](eawr::units::LoadInput& load, std::atomic<bool>&) {
        load.model = [&](const std::string_view path) -> const eawr::assets::Model* {
            calls.add(std::string(path));
            if (path.find("crew_body_63") != std::string_view::npos) throw std::runtime_error("model lookup failed");
            return find(path);
        };
    });
    ends("cancelled", "a cancel", [&](eawr::units::LoadInput& load, std::atomic<bool>& cancel) {
        load.model = [&](const std::string_view path) -> const eawr::assets::Model* {
            calls.add(std::string(path));
            if (path.find("crew_body_63") != std::string_view::npos) cancel = true;
            return find(path);
        };
    });
    ends("model lookup failed", "a cancel together with a failure", [&](eawr::units::LoadInput& load, std::atomic<bool>& cancel) {
        load.model = [&](const std::string_view path) -> const eawr::assets::Model* {
            calls.add(std::string(path));
            if (path.find("crew_body_63") == std::string_view::npos) return find(path);
            cancel = true;
            throw std::runtime_error("model lookup failed");
        };
    });

    // Profile times that cannot be added are left out, also while a failed load unwinds.
    {
        const StepHook failing(&fail_every_merge);
        eawr::core::load_profile::Recording recording;
        eawr::core::load_profile::active = &recording;
        input.decode_threads = 3;
        const auto got = eawr::units::load_unit_tables(input);
        auto throwing = input;
        throwing.model = [&](std::string_view) -> const eawr::assets::Model* { throw std::runtime_error("model lookup failed"); };
        const auto end = outcome(throwing);
        eawr::core::load_profile::active = nullptr;
        expect(got && got.value() == expected, "a profile that cannot be merged does not touch the tables");
        expect(end == "model lookup failed", "a profile that cannot be merged does not hide the load's failure");
    }
}

// Installed data: `input` as given and every game object type of the catalog, one after the other against side by side.
void compare_decode_threads(eawr::units::LoadInput input, const std::string_view label) {
    const auto timed = [](const eawr::units::LoadInput& load, const unsigned threads, double& ms) {
        auto copy = load;
        copy.decode_threads = threads;
        const auto start = std::chrono::steady_clock::now();
        auto tables = eawr::units::load_unit_tables(copy);
        ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return tables;
    };
    auto every = input;
    every.model = {}; // the rows alone; the load as given covers the models
    every.campaign_scene = true;
    every.types.clear();
    for (const auto& definition : input.catalog->definitions())
        if (definition.namespace_winner && definition.category == eawr::data::Category::game_object) every.types.push_back(definition.id);
    for (const auto& [name, load] : {std::pair<std::string_view, const eawr::units::LoadInput&>{"default types", input}, {"every type", every}}) {
        double warm_ms{}, serial_ms{}, crew_ms{};
        // The model lookups of each load, in order.
        Calls calls;
        auto watched = load;
        if (load.model) watched.model = [&calls, model = load.model](const std::string_view path) { calls.add(std::string(path)); return model(path); };
        (void)timed(watched, 1, warm_ms); // the resolved objects are cached for both sides
        calls.rows.clear();
        const auto serial = timed(watched, 1, serial_ms);
        const auto serial_calls = std::exchange(calls.rows, {});
        const auto crew = timed(watched, 4, crew_ms);
        expect(calls.rows == serial_calls && !calls.elsewhere, "four threads look the installed models up as a serial load does");
        expect(serial && crew, "both installed loads succeed");
        if (!serial || !crew) return;
        expect(crew.value() == serial.value(), "four threads give the serial tables on installed data");
        std::cout << "decode threads, " << label << ", " << name << ": " << serial.value().units.size() << " types, ms first "
                  << warm_ms << ", " << serial_calls.size() << " models, serial " << serial_ms << ", four threads " << crew_ms << '\n';
    }
}

} // namespace unit_tables_test_support
