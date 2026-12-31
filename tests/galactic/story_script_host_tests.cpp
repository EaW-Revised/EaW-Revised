#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/fleets.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../src/script/foc/mode_time.hpp"
#include "../../src/campaign/galactic_object_perception.hpp"
#include "../../src/script/foc/galactic_ai_world.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <functional>
#include <utility>
#include <vector>

// The galactic story-script host (WST-20 (3), WST-53..55): the plot engine's per-event Lua callback request, the
// script content bound to sub-plots, the instances' start, the forwarded Story_Event_Trigger calls, the named
// refusals and the save round trip. Synthetic module names and bodies only.
namespace {
namespace st = eawr::sim::galactic::story;
namespace auth = eawr::script::authoritative;
namespace cpn = eawr::campaign;
using eawr::sim::math::Fixed;
using eawr::testing::take;
using galactic_test::expect;

void write(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
}

st::SubPlotDef sub(std::string name, std::string script, std::vector<st::EventDef> events) {
    st::SubPlotDef out;
    out.name = std::move(name); out.script = std::move(script); out.owner = 1; out.events = std::move(events);
    return out;
}
st::EventDef start_event(std::string authored) {
    st::EventDef e;
    e.name = st::upper(authored); e.authored_name = std::move(authored); e.type = "STORY_ELAPSED"; e.params[0] = {"0"};
    return e;
}

void engine_requests_callbacks() {
    std::vector<st::SubPlotDef> subs{
        sub("Scripted.xml", "Probe_Script", {start_event("Mixed_Case_Start")}),
        sub("Plain.xml", "", {start_event("Plain_Start")}),
    };
    auto engine = take(st::Engine::create({}, {{1, "plot.xml"}}, subs));
    take(engine.service(Fixed::from_raw(0), false));
    const auto calls = engine.take_script_calls();
    expect(calls.size() == 1 && calls[0].subplot == 0 && calls[0].event == "Mixed_Case_Start",
        "WST-20 (3)/55 a scripted sub-plot's triggered event requests Story_Event_Trigger in its authored spelling; an unscripted one asks nothing");
    expect(engine.take_script_calls().empty(), "the requests are taken once");
    expect(engine.triggered("Scripted.xml", "MIXED_CASE_START") && engine.triggered("Plain.xml", "PLAIN_START"), "the events trigger as before");
    auto again = take(st::Engine::create({}, {{1, "plot.xml"}}, subs));
    take(again.service(Fixed::from_raw(0), false));
    auto saved = again.state();
    auto restored = take(st::Engine::create({}, {{1, "plot.xml"}}, subs));
    take(restored.restore(saved));
    expect(restored.take_script_calls().empty(), "a restored engine owes no callbacks");
}

constexpr std::string_view library = R"LUA(
Hits = 0
Defined = 0
Last = "none"
function Base_Definitions() Defined = Defined + 1 end
function Story_Event_Trigger(name) Last = name; Hits = Hits + 1 end
function Fault_Callback() error('injected callback failure') end
function main()
    while true do coroutine.yield(true) end
end
)LUA";

void object_modules(const std::filesystem::path& root) {
    std::filesystem::remove_all(root);
    const auto data = root / "loose";
    write(data / "scripts" / "library" / "helper.lua", "function helper() return 1 end\n");
    write(data / "scripts" / "gameobject" / "beacon.lua", R"LUA(
require('helper')
Count = 0
function Base_Definitions() ServiceRate = 1 end
function main() while true do Count = Count + helper(); coroutine.yield(true) end end
)LUA");
    write(data / "scripts" / "gameobject" / "sleeping.lua", R"LUA(
function Base_Definitions() ServiceRate = 0 end
function Sleep(seconds)
    local start = GetCurrentTime()
    while GetCurrentTime() - start < seconds do coroutine.yield(true) end
end
function main() Count = 1; Sleep(0.1); Count = 2; while true do coroutine.yield(true) end end
)LUA");
    write(data / "scripts" / "gameobject" / "broken.lua", "error('injected object chunk failure')\n");
    write(data / "scripts" / "gameobject" / "rate_later.lua",
        "function Base_Definitions() end\nfunction main() Count = 1; coroutine.yield(true) end\n");
    write(data / "scripts" / "story" / "unrelated.lua", "error('unrelated')\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-host"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, " Beacon "}, {8, "Missing"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    expect(content->types().size() == 1 && content->types().at(7) == "data/scripts/gameobject/beacon.lua",
        "object modules resolve authored names without depending on a story plot");
    expect(content->modules().size() == 6 && content->notes().size() == 1,
        "the object host pins the mounted modules of its search folders and reports a missing script");
    expect(content->fingerprint() == take(cpn::GalacticObjectScripts::load(files, types))->fingerprint(),
        "object module identity is deterministic");
    std::optional<std::uint64_t> first_stamp_bits;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auth::SessionConfig config; config.galactic_clock = true;
        auto scheduler = take(content->create_scheduler(config));
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        eawr::sim::galactic::CensusObject actor{};
        actor.id = 42; actor.original_type = actor.current_type = 7;
        const std::vector actors{actor};
        expect(take(content->reconcile(scheduler, actors, executor)).empty()
            && scheduler.object_scripts().size() == 1, "a live scripted actor attaches once");
        expect(take(content->reconcile(scheduler, actors, executor)).empty()
            && scheduler.object_scripts().size() == 1, "reconciliation retains the existing attachment");
        expect(take(content->service(scheduler, 1, executor)).diagnostics.empty(), "object definitions and thread start");
        expect(take(content->service(scheduler, 2, executor)).diagnostics.empty(), "new object thread pumps");
        const auto id = scheduler.object_scripts().front().instance;
        const auto count = take(scheduler.read_global(id, "Count"));
        expect(count && std::get<eawr::script::numeric::LuaNumber>(count->data) == eawr::script::numeric::LuaNumber(1),
            "object thread sees its mounted library");
        const auto first_stamp = take(scheduler.read_global(id, "LastService"));
        const auto* stamp = first_stamp ? std::get_if<eawr::script::numeric::LuaNumber>(&first_stamp->data) : nullptr;
        expect(stamp && *stamp <= eawr::script::numeric::LuaNumber(0) && *stamp >= eawr::script::numeric::LuaNumber(-1),
            "the first continuing object pump stamps a synchronized negative offset within its service rate");
        if (stamp) {
            if (!first_stamp_bits) first_stamp_bits = stamp->repr;
            expect(*first_stamp_bits == stamp->repr, "the first service offset agrees across worker counts");
        }
        const auto saved = take(scheduler.save());
        auto restored = take(content->create_scheduler(config));
        take(restored.load(saved));
        expect(take(content->reconcile(restored, actors, executor)).empty()
            && restored.object_scripts() == scheduler.object_scripts(), "restore keeps the object attachment");
        expect(take(content->service(scheduler, 3, executor)).diagnostics.empty(), "throttled object service succeeds");
        expect(take(content->service(restored, 3, executor)).diagnostics.empty()
            && take(restored.state_hash()) == take(scheduler.state_hash()), "restored object service continues identically");
        const auto throttled = take(scheduler.read_global(id, "Count"));
        const bool due_again = stamp && eawr::script::foc::tactical_ai_detail::mode_seconds(3) - *stamp
            > eawr::script::numeric::LuaNumber(1);
        expect(throttled && std::get<eawr::script::numeric::LuaNumber>(throttled->data)
                == eawr::script::numeric::LuaNumber(due_again ? 2 : 1),
            "object service honors its authored rate and first random offset");
        auto moved = actor; moved.owner = 2; moved.planet = 19; moved.container = 25;
        expect(take(content->reconcile(scheduler, std::vector{moved}, executor)).empty()
            && scheduler.object_scripts().front().instance == id, "a change of owner or parent retains the object script");
        const auto retained = take(scheduler.read_global(id, "Count"));
        expect(retained && std::get<eawr::script::numeric::LuaNumber>(retained->data)
                == eawr::script::numeric::LuaNumber(due_again ? 2 : 1),
            "a parent or owner change retains the script state");
        actor.delete_pending = true;
        expect(take(content->reconcile(scheduler, std::vector{actor}, executor)).empty()
            && scheduler.object_scripts().empty(), "a deleting actor detaches");
    }
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> sleeping_type{{9, "Sleeping"}};
    const auto sleeping = take(cpn::GalacticObjectScripts::load(files, sleeping_type));
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auth::SessionConfig config; config.galactic_clock = true; config.tick_duration = {1, 30};
        auto live = take(sleeping->create_scheduler(config));
        eawr::sim::galactic::CensusObject actor{}; actor.id = 99; actor.original_type = actor.current_type = 9;
        expect(take(sleeping->reconcile(live, std::vector{actor}, executor)).empty(), "sleeping object attaches");
        expect(take(sleeping->service(live, 1, executor)).diagnostics.empty()
            && take(sleeping->service(live, 2, executor)).diagnostics.empty(), "sleeping object starts");
        const auto id = live.object_scripts().front().instance;
        const auto sleeping_count = take(live.read_global(id, "Count"));
        expect(sleeping_count && std::get<eawr::script::numeric::LuaNumber>(sleeping_count->data)
            == eawr::script::numeric::LuaNumber(1), "sleeping object is suspended before its continuation");
        const auto saved = take(live.save());
        auto restored = take(sleeping->create_scheduler(config));
        take(restored.load(saved));
        for (std::uint64_t frame = 3; frame <= 8; ++frame) {
            expect(take(sleeping->service(live, frame, executor)).diagnostics.empty()
                && take(sleeping->service(restored, frame, executor)).diagnostics.empty(), "sleeping object resumes cleanly");
            expect(take(live.state_hash()) == take(restored.state_hash()), "sleeping object restore follows the same state");
        }
        const auto resumed = take(restored.read_global(id, "Count"));
        expect(resumed && std::get<eawr::script::numeric::LuaNumber>(resumed->data)
            == eawr::script::numeric::LuaNumber(2), "sleeping object resumes after the saved wait");
    }
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> late_rate_type{{11, "Rate_Later"}};
    const auto late_rate = take(cpn::GalacticObjectScripts::load(files, late_rate_type));
    auth::SessionConfig late_rate_config; late_rate_config.galactic_clock = true;
    auto late = take(late_rate->create_scheduler(late_rate_config));
    eawr::sim::galactic::CensusObject late_actor{}; late_actor.id = 102; late_actor.original_type = late_actor.current_type = 11;
    const eawr::sim::InlineExecutor late_executor;
    expect(take(late_rate->reconcile(late, std::vector{late_actor}, late_executor)).empty(), "late-rate object attaches");
    expect(take(late_rate->service(late, 1, late_executor)).diagnostics.empty()
        && take(late_rate->service(late, 2, late_executor)).diagnostics.empty(), "unrated object initializes");
    const auto late_id = late.object_scripts().front().instance;
    const auto before_rate = take(late.read_global(late_id, "Count"));
    expect(before_rate && std::holds_alternative<std::monostate>(before_rate->data),
        "an object with no numeric ServiceRate does not pump");
    auth::ScriptEvent set_rate;
    set_rate.key = {3, auth::first_simulation_producer, late_id, 10}; set_rate.target = late_id;
    set_rate.kind = auth::ScriptEvent::Kind::assign; set_rate.name = "ServiceRate";
    set_rate.parameter = auth::Value::text("not numeric");
    take(late.submit_event(set_rate));
    expect(take(late_rate->service(late, 3, late_executor)).diagnostics.empty(), "non-numeric rate assignment is delivered");
    const auto during_rate = take(late.read_global(late_id, "Count"));
    expect(during_rate && std::holds_alternative<std::monostate>(during_rate->data), "non-numeric rate does not start the thread");
    set_rate.key.tick = 4; set_rate.parameter = auth::Value::number(eawr::script::numeric::LuaNumber(0));
    take(late.submit_event(std::move(set_rate)));
    expect(take(late_rate->service(late, 4, late_executor)).diagnostics.empty(), "numeric rate assignment is delivered");
    const auto assigned = take(late.read_global(late_id, "Count"));
    expect(assigned && std::holds_alternative<std::monostate>(assigned->data), "a new rate is read at the next visit");
    expect(take(late_rate->service(late, 5, late_executor)).diagnostics.empty(), "new numeric rate admits a pump");
    const auto late_count = take(late.read_global(late_id, "Count"));
    expect(late_count && std::get<eawr::script::numeric::LuaNumber>(late_count->data)
        == eawr::script::numeric::LuaNumber(1), "the newly admitted object thread runs once");
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> broken_type{{10, "Broken"}};
    const auto broken = take(cpn::GalacticObjectScripts::load(files, broken_type));
    auth::SessionConfig broken_config; broken_config.galactic_clock = true;
    auto failed = take(broken->create_scheduler(broken_config));
    eawr::sim::galactic::CensusObject failed_actor{}; failed_actor.id = 101; failed_actor.original_type = failed_actor.current_type = 10;
    const eawr::sim::InlineExecutor broken_executor;
    expect(take(broken->reconcile(failed, std::vector{failed_actor}, broken_executor)).size() == 1
        && failed.instances().empty() && failed.object_scripts().size() == 1,
        "a failed object chunk is diagnosed while its attachment remains known");
    expect(take(broken->reconcile(failed, std::vector{failed_actor}, broken_executor)).empty(),
        "an unchanged failed attachment is not retried each service");
    const auto failed_save = take(failed.save());
    auto failed_restored = take(broken->create_scheduler(broken_config));
    take(failed_restored.load(failed_save));
    expect(take(broken->reconcile(failed_restored, std::vector{failed_actor}, broken_executor)).empty()
        && failed_restored.instances().empty(), "a failed attachment is not retried on restore");
    {
        // #9050: an object script diagnostic names the script module, the type's XML name, the object id and the tick.
        const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> type_names{{7, "BEACON"}};
        const auto named = take(cpn::GalacticObjectScripts::load(files, types, type_names));
        expect(named->fingerprint() == content->fingerprint(), "#9050 the type names are log text and never change the content fingerprint");
        eawr::sim::galactic::CensusObject beacon{}; beacon.id = 101; beacon.original_type = beacon.current_type = 7;
        eawr::sim::galactic::CensusObject other{}; other.id = 202; other.original_type = other.current_type = 9;
        std::vector<auth::ScriptDiagnostic> rows;
        const auto row = [](std::uint64_t instance, std::uint64_t tick, std::string text) {
            auth::ScriptDiagnostic made; made.code = "EAWR-SCRIPT-0211"; made.message = std::move(text); made.tick = tick; made.instance = instance;
            return made;
        };
        constexpr std::uint64_t base = std::uint64_t{1} << 40;
        rows.push_back(row(base + 101, 5, "thread 0: boom"));
        rows.push_back(row(base + 202, 6, "thread 1: boom"));
        rows.push_back(row(base + 303, 7, "thread 2: boom"));
        rows.push_back(row(41, 8, "story row"));
        rows.push_back(row(base + 101, 9, "data/scripts/gameobject/beacon.lua: failed to load"));
        named->describe_diagnostics(rows, std::vector{beacon, other});
        expect(rows[0].message == "data/scripts/gameobject/beacon.lua (BEACON): thread 0: boom",
            "#9050 the row names the script and the object type");
        expect(rows[1].message == "object (unknown type): thread 1: boom", "#9050 an object without a named type");
        expect(rows[2].message == "object (unknown type): thread 2: boom", "#9050 a removed object");
        expect(rows[3].message == "story row", "#9050 a row of another host is left alone");
        expect(rows[4].message == "data/scripts/gameobject/beacon.lua: failed to load", "#9050 a load failure already names its module");
        // Published: one fault of two objects of one type is one line with a count and the first object; a single one names it.
        eawr::sim::galactic::CensusObject twin = beacon; twin.id = 102;
        std::vector<auth::ScriptDiagnostic> fresh{row(base + 102, 5, "thread 0: boom"), row(base + 101, 5, "thread 0: boom"),
            row(base + 202, 6, "thread 1: other")};
        named->describe_diagnostics(fresh, std::vector{beacon, twin, other});
        const auto published = cpn::publish_object_script_diagnostics(fresh);
        expect(published.size() == 2, "#9050 the same fault of two objects is one published line");
        expect(published.size() == 2 && published[0].message
                == "object script: data/scripts/gameobject/beacon.lua (BEACON): thread 0: boom (2 instances, first object #101 tick 5)",
            ("#9050 the grouped line counts the objects and names the first: " + (published.empty() ? std::string{} : published[0].message)).c_str());
        expect(published.size() == 2 && published[1].message == "object script: object (unknown type): thread 1: other (object #202 tick 6)",
            "#9050 a single object's line names it and its tick");
    }
    auto duplicate = types; duplicate.push_back({8, "Beacon"});
    expect(!cpn::GalacticObjectScripts::load(files, duplicate), "duplicate scripted type identities are rejected");
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> no_scripts{{7, ""}};
    expect(take(cpn::GalacticObjectScripts::load(files, no_scripts))->modules().empty(), "empty object inventories pin no scripts");
    cpn::GalacticObjectQueryCatalog query;
    eawr::units::UnitTables vocabulary;
    eawr::units::UnitType loaded;
    loaded.id = "BEACON"; loaded.category_bits = 2; loaded.property_bits = 4;
    vocabulary.units.push_back(loaded);
    vocabulary.categories.push_back({"vehicle", 8});
    vocabulary.properties.push_back({"rare", 16});
    const std::vector<std::pair<std::string, eawr::sim::galactic::TypeId>> names{{"BEACON", 7}};
    const auto built = take(cpn::make_galactic_object_query_catalog(vocabulary, names));
    expect(built.types.at(7).categories == 2 && built.types.at(7).properties == 4
        && built.categories.at("VEHICLE") == 8 && built.properties.at("RARE") == 16,
        "object query vocabulary uses loaded type and enum masks");
    const std::vector<std::pair<std::string, eawr::sim::galactic::TypeId>> missing{{"ABSENT", 8}};
    const auto unqualified = take(cpn::make_galactic_object_query_catalog(vocabulary, missing));
    expect(unqualified.names.at("ABSENT") == 8 && !unqualified.types.at(8).qualified,
        "object query retains known identities without inventing missing type flags");
    const std::vector<std::pair<std::string, eawr::sim::galactic::TypeId>> aliases{{"BEACON", 9}, {"beacon", 7}};
    const auto duplicate_names = take(cpn::make_galactic_object_query_catalog(vocabulary, aliases));
    expect(duplicate_names.names.at("BEACON") == 7 && duplicate_names.types.size() == 2,
        "repeated authored names keep all type identities and resolve the first identity deterministically");
    query.types.emplace(7, cpn::GalacticObjectQueryType{7, "BEACON", 2, 4});
    query.types.emplace(8, cpn::GalacticObjectQueryType{8, "OTHER", 8, 16});
    query.names = {{"BEACON", 7}, {"OTHER", 8}};
    query.categories = {{"VEHICLE", 8}}; query.properties = {{"RARE", 16}};
    const auth::ValueList filters{auth::Value{auth::Handle{2, 1}}, auth::Value{auth::Handle{3, 7}},
        auth::Value::text("vehicle"), auth::Value::text("RARE")};
    const auto filter = take(cpn::parse_galactic_object_filter(filters, query));
    eawr::sim::galactic::CensusObject actor{}; actor.id = 42; actor.owner = 1;
    actor.original_type = 7; actor.current_type = 8;
    expect(take(cpn::matches_galactic_object_filter(filter, actor, &query.types.at(8))),
        "object query intersects owner, original type and qualified flags");
    actor.owner = 2;
    expect(!take(cpn::matches_galactic_object_filter(filter, actor, &query.types.at(8))), "object query uses exact ownership");
    expect(!cpn::parse_galactic_object_filter({}, query)
        && !cpn::parse_galactic_object_filter({auth::Value::text("unknown")}, query),
        "empty or unknown object filters are rejected");
    query.properties.emplace("BEACON", 16);
    const auto ambiguous = take(cpn::parse_galactic_object_filter({auth::Value::text("beacon")}, query));
    expect(ambiguous.properties == 16 && !ambiguous.type, "property names take precedence over type names");
    expect(!cpn::matches_galactic_object_filter(ambiguous, actor, nullptr),
        "missing qualified flags cannot fabricate a category or property match");
    actor.owner = 1; actor.planet = 12;
    const std::vector view{actor};
    const eawr::sim::InlineExecutor query_executor;
    const auto handle = auth::Value{auth::Handle{1, 42}};
    const auto found = take(cpn::query_galactic_object_view("galactic.object_find_all", filters, view, query, query_executor));
    expect(std::get<auth::ValueList>(found.front().data).size() == 1, "object view enumerates matching live actors");
    const auto original = take(cpn::query_galactic_object_view("galactic.object_type", {handle}, view, query, query_executor));
    expect(std::get<auth::Handle>(original.front().data).id == 7, "Get_Type returns original type (WGA-312)");
    const auto location = take(cpn::query_galactic_object_view("galactic.object_planet", {handle}, view, query, query_executor));
    expect(std::get<auth::Handle>(location.front().data).id == 12, "object view resolves its containing planet");
    const auto absent = take(cpn::query_galactic_object_view("galactic.object_valid", {auth::Value{auth::Handle{1, 99}}}, view, query, query_executor));
    expect(!std::get<bool>(absent.front().data), "removed objects are invalid");
    auto second = actor; second.id = 44;
    auto deleting = actor; deleting.id = 45; deleting.delete_pending = true;
    const std::vector ordered_view{actor, second, deleting};
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        const auto result = take(cpn::query_galactic_object_view("galactic.object_find_all", filters, ordered_view, query, threaded));
        const auto& matches = std::get<auth::ValueList>(result.front().data);
        expect(matches.size() == 2 && std::get<auth::Handle>(matches[0].data).id == 44
            && std::get<auth::Handle>(matches[1].data).id == 42,
            "object enumeration excludes pending deletion and lists newest first on every worker count (RGC-113)");
    }
}

void host(const std::filesystem::path& root) {
    std::filesystem::remove_all(root);
    const auto data = root / "loose";
    write(data / "scripts" / "library" / "storyprobe.lua", std::string(library));
    write(data / "scripts" / "story" / "Probe_Script.lua", "require(\"StoryProbe\")\n");
    write(data / "scripts" / "story" / "Other_Script.lua", "require(\"StoryProbe\")\n");
    write(data / "scripts" / "story" / "Free_Script.lua", "require(\"StoryProbe\")\nfunction main() GameRandom.Free_Random(1, 2) end\n");
    write(data / "scripts" / "story" / "Dist_Script.lua", "require(\"StoryProbe\")\nfunction main() DiscreteDistribution.Create().Insert(1, 1) end\n");
    write(data / "scripts" / "story" / "Fault_Script.lua", "require(\"StoryProbe\")\nfunction main() Find_Hint(\"Empire\") end\n");
    write(data / "scripts" / "story" / "Sound_Script.lua", "function Base_Definitions() end\nfunction main() EmitSound() end\n");
    write(data / "xml" / "unrelated.xml", "<Unrelated/>");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-host"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));

    const std::vector<st::SubPlotDef> subs{
        sub("A.xml", "Probe_Script", {}), sub("B.xml", "", {}), sub("C.xml", "Missing_Script", {}),
        sub("D.xml", "Other_Script", {}), sub("E.xml", "Free_Script", {}), sub("F.xml", "Dist_Script", {}), sub("G.xml", "Fault_Script", {})};
    const auto none = take(cpn::GalacticStoryScripts::load(files, std::vector<st::SubPlotDef>{subs[1]}));
    expect(none->entries().empty() && none->modules().empty(), "plots naming no script pin nothing");

    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    expect(content->entries().size() == 6, "every scripted sub-plot has an entry, the unscripted one has none");
    const auto* a = content->find("A.xml");
    const auto* c = content->find("C.xml");
    expect(a && a->instance == cpn::first_story_script_instance + 1 && !a->module.empty(), "an entry is bound to its Story module and the sub-plot's table position");
    expect(c && c->module.empty() && content->notes().size() == 1 && content->notes()[0].find("Missing_Script") != std::string::npos,
        "a script that names no Story module runs no Lua and is listed in the notes");
    expect(content->modules().size() == 7 && !content->modules().contains("data/xml/unrelated.xml"), "only Library and Story modules are pinned");
    expect(content->fingerprint().size() == 64 && content->fingerprint() == take(cpn::GalacticStoryScripts::load(files, subs))->fingerprint(),
        "the content identity is stable");

    auth::SessionConfig config;
    config.seed = 77; config.galactic_clock = true; config.tick_duration = {1, 30};
    {
        const auto sound = take(cpn::GalacticStoryScripts::load(files, std::vector<st::SubPlotDef>{sub("Sound.xml", "Sound_Script", {})}));
        const auto make_sound = [&](const bool enabled) {
            auto scripts = take(cpn::create_galactic_story_scheduler(*sound, config));
            take(scripts.register_binding("EmitSound", [enabled](auth::BindingContext& context, const auth::ValueList&) {
                if (enabled) context.issue_presentation("test.presentation", {auth::Value::text("GUI_Text_Hint_SFX")});
                return eawr::core::Result<auth::ValueList>::success({});
            }));
            std::vector<std::string> notes;
            take(cpn::start_galactic_story_scripts(scripts, *sound, notes));
            expect(notes.empty(), "story sound fixture starts");
            return scripts;
        };
        auto quiet = make_sound(false); auto sounding = make_sound(true);
        const eawr::sim::InlineExecutor inline_executor;
        auth::ServiceOptions time; time.time_tick = 1;
        const auto a = take(quiet.service(inline_executor, time));
        const auto b = take(sounding.service(inline_executor, time));
        expect(a.presentation.empty() && b.presentation.size() == 1, "story presentation stages only in the enabled run");
        expect(take(quiet.state_hash()) == take(sounding.state_hash()) && take(quiet.sync_hash()) == take(sounding.sync_hash())
            && take(quiet.save()) == take(sounding.save()), "story presentation leaves script hashes and save unchanged");
    }

    const auto make = [&] {
        auto scripts = take(cpn::create_galactic_story_scheduler(*content, config));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(scripts, *content, notes));
        expect(notes.empty(), "every Story module of the mounted data starts");
        return scripts;
    };
    auto scripts = make();
    const eawr::sim::InlineExecutor executor;
    auth::ServiceOptions options; options.time_tick = 1;
    auto first = take(scripts.service(executor, options));
    const auto number = [&](std::uint64_t instance, std::string_view name) {
        const auto value = take(scripts.read_global(instance, name));
        const auto* n = value ? std::get_if<eawr::script::numeric::LuaNumber>(&value->data) : nullptr;
        return n ? n->repr : ~std::uint64_t{};
    };
    expect(number(a->instance, "Defined") == eawr::script::numeric::LuaNumber(1).repr, "Base_Definitions runs once before the first pump");
    const auto codes_of = [&](const auth::ServiceReport& report, std::string_view code) {
        std::size_t n{};
        for (const auto& row : report.diagnostics) if (row.code == code) ++n;
        return n;
    };
    bool only_find_player = true;
    for (const auto& row : first.diagnostics)
        if (row.code == auth::codes::script_error && row.message.find("Find_Hint") == std::string::npos) only_find_player = false;
    expect(codes_of(first, auth::codes::forbidden_capability) == 0 && only_find_player,
        "GameRandom.Free_Random and DiscreteDistribution.Create run (RGC-190..199); only the unbound Find_Hint ends a script");
    bool named_fault = false;
    for (const auto& row : first.diagnostics)
        named_fault = named_fault || (row.message.find(std::string(auth::codes::missing_api)) != std::string::npos && row.message.find("Find_Hint") != std::string::npos);
    expect(named_fault, "an unbound engine function faults with its own name");
    // An uncaught error ends the failing thread, not the story script: nothing is retired.
    const auto failed_script = content->find("G.xml")->instance;
    expect(content->subplots_of(std::vector<std::uint64_t>{failed_script, 987654}) == std::vector<std::string>{"G.xml"}
        && content->subplots_of({}).empty(), "a failed script instance maps back to its sub-plot, unknown instances to nothing");
    const auto running = scripts.instances();
    expect(scripts.retired_instances().empty() && first.load_notes.empty()
        && std::binary_search(running.begin(), running.end(), failed_script),
        "the unbound story function ends its thread; the script is not retired and no runtime LoadNote is written");

    // The calls: the scripted sub-plot is called; the unscripted, the unbound and the unknown ones are dropped.
    std::uint64_t sequence = 0;
    const std::vector<st::ScriptCall> calls{{0, "Probe_Event"}, {1, "Ignored"}, {2, "Ignored"}, {6, "Ignored_Retired"}, {0, "Second_Event"}};
    take(cpn::forward_galactic_story_calls(scripts, *content, subs, calls, sequence));
    expect(sequence == 3, "only calls for running scripts take an event sequence (the script whose thread failed still runs)");
    options.time_tick = 2;
    const auto second = take(scripts.service(executor, options));
    expect(second.diagnostics.empty() || codes_of(second, auth::codes::script_error) == 0, "the calls raise no script error");
    expect(number(a->instance, "Hits") == eawr::script::numeric::LuaNumber(2).repr, "each forwarded call reaches Story_Event_Trigger once, in order");
    const auto last = take(scripts.read_global(a->instance, "Last"));
    const auto* text = last ? std::get_if<std::string>(&last->data) : nullptr;
    expect(text && *text == "Second_Event", "the callback receives the authored event name");
    expect(number(content->find("D.xml")->instance, "Hits") == eawr::script::numeric::LuaNumber(0).repr, "another sub-plot's script is not called");
    const std::vector<st::ScriptCall> outside{{99, "X"}};
    expect(!cpn::forward_galactic_story_calls(scripts, *content, subs, outside, sequence), "a call outside the plot table is refused");

    // Persistence: the saved scripts restore into a fresh scheduler of the same content with the same state.
    const auto saved = take(scripts.save());
    auto reloaded = take(cpn::create_galactic_story_scheduler(*content, config));
    take(reloaded.load(saved));
    expect(reloaded.retired_instances().empty() && reloaded.instances() == scripts.instances(),
        "story restore keeps the scripts that had a failed thread running");
    expect(take(reloaded.state_hash()) == take(scripts.state_hash()), "a restored story scheduler has the saved state");
    options.time_tick = 3; take(scripts.service(executor, options));
    take(reloaded.service(executor, options));
    expect(take(reloaded.state_hash()) == take(scripts.state_hash()), "the restored scheduler services like the original");

    // Worker equality: the same start gives the same state on 1, 2, 4 and 8 workers.
    std::string reference;
    for (const std::size_t workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        auto one = make();
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        auth::ServiceOptions step; step.time_tick = 1;
        take(one.service(threaded, step));
        std::uint64_t counter = 0;
        take(cpn::forward_galactic_story_calls(one, *content, subs, calls, counter));
        step.time_tick = 2;
        take(one.service(threaded, step));
        const auto hash = take(one.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "story script state is equal on " + std::to_string(workers) + " workers");
    }
    auto callback = make();
    options.time_tick = 1; take(callback.service(executor, options));
    auth::ScriptEvent fault;
    fault.key = {2, auth::first_simulation_producer, a->instance, 0};
    fault.target = a->instance; fault.kind = auth::ScriptEvent::Kind::call; fault.name = "Fault_Callback";
    take(callback.submit_event(std::move(fault)));
    options.time_tick = 2;
    const auto faulted = take(callback.service(executor, options));
    const auto survivors = callback.instances();
    expect(faulted.load_notes.empty() && callback.retired_instances().empty()
        && std::binary_search(survivors.begin(), survivors.end(), a->instance)
        && std::binary_search(survivors.begin(), survivors.end(), content->find("D.xml")->instance),
        "uncaught story callback failure ends that call only; no script is retired");
    std::uint64_t after_fault = 0;
    take(cpn::forward_galactic_story_calls(callback, *content, subs, calls, after_fault));
    expect(after_fault == 3, "later story requests still reach the scripts that are running");
    options.time_tick = 3;
    expect(take(callback.service(executor, options)).load_notes.empty(), "story service continues without repeated retirement notes");
}
// One sub-plot whose script body is `body`: the scheduler of the story host after its first service, the report of that
// service and the instance. Every call of one test builds the same sub-plot position, so the instance is the same and two
// runs differ only in the script (RGC-192..196 compare stream positions this way).
struct Scripted {
    std::shared_ptr<const cpn::GalacticStoryScripts> content;
    std::vector<st::SubPlotDef> subs;
    auth::ScriptScheduler scripts;
    auth::ServiceReport first;
    std::uint64_t instance{};
};

auth::SessionConfig story_config(std::uint64_t seed) {
    auth::SessionConfig config;
    config.seed = seed; config.galactic_clock = true; config.tick_duration = {1, 30};
    return config;
}

Scripted run_scripted(const std::filesystem::path& root, const std::string& name, const std::string& body, bool multiplayer = false,
    std::uint64_t seed = 4242, const eawr::sim::PartitionExecutor& executor = eawr::sim::InlineExecutor{},
    const cpn::GalacticStoryPlayers& players = {}, auth::GalacticSnapshotReader reader = {}) {
    const auto data = root / name / "loose";
    std::filesystem::remove_all(root / name);
    write(data / "scripts" / "story" / "Rand_Script.lua", body);
    eawr::vfs::MountSpec mount; mount.layer_id = "story-random-" + name; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    auto subs = std::vector<st::SubPlotDef>{sub("R.xml", "Rand_Script", {})};
    auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    auto scripts = take(cpn::create_galactic_story_scheduler(*content, story_config(seed), multiplayer, players, std::move(reader)));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(scripts, *content, notes));
    expect(notes.empty(), "the random-test script starts");
    auth::ServiceOptions options; options.time_tick = 1;
    auto report = take(scripts.service(executor, options));
    const auto instance = content->find("R.xml")->instance;
    return Scripted{std::move(content), std::move(subs), std::move(scripts), std::move(report), instance};
}

std::optional<eawr::script::numeric::LuaNumber> number_global(Scripted& run, std::string_view name) {
    const auto value = take(run.scripts.read_global(run.instance, name));
    const auto* n = value ? std::get_if<eawr::script::numeric::LuaNumber>(&value->data) : nullptr;
    return n ? std::optional(*n) : std::nullopt;
}
bool flag_global(Scripted& run, std::string_view name) {
    const auto value = take(run.scripts.read_global(run.instance, name));
    const auto* b = value ? std::get_if<bool>(&value->data) : nullptr;
    return b && *b;
}
std::int64_t integer_global(Scripted& run, std::string_view name) {
    const auto n = number_global(run, name);
    return n ? static_cast<std::int64_t>(static_cast<std::int32_t>(*n)) : -1;
}
std::size_t count_code(const auth::ServiceReport& report, std::string_view code) {
    std::size_t n{};
    for (const auto& row : report.diagnostics) if (row.code == code) ++n;
    return n;
}
// L-61: a script error of the original. `call` runs twice, then the thread yields and runs it a third time: each of the first two
// is reported (the thread runs on past the first), and the script ends with that pass, so the third never runs.
std::string script_error_pass(const std::string& setup, const std::string& call) {
    return "function main()\n" + setup + "\n    " + call + "\n    " + call + "\n    coroutine.yield(true)\n    " + call + "\nend\n";
}
bool ends_after_its_pass(const Scripted& run) {
    const auto& removed = run.first.removed_instances;
    return count_code(run.first, auth::codes::invalid_request) == 2 && count_code(run.first, auth::codes::script_error) == 0
        && std::find(removed.begin(), removed.end(), run.instance) != removed.end();
}

// #7073 (FS-44, WGS-140): the authored scoring module's Base_Definitions runs once, first, in an instance of its own; what it sets through
// GlobalValue.Set is what a plot's script reads from its first line on (a chunk's load, its Base_Definitions, its main). Synthetic names only.
struct ScoringFixture {
    std::shared_ptr<const cpn::GalacticStoryScripts> content;
    std::vector<st::SubPlotDef> subs;
};
ScoringFixture scoring_fixture(const std::filesystem::path& root, const std::string& name, const std::string& constants,
    const std::string& scoring_body, bool sibling = true, const std::string& reader_body = {}, bool plots = true) {
    const auto data = root / name / "loose";
    std::filesystem::remove_all(root / name);
    write(data / "scripts" / "library" / "storyprobe.lua", std::string(library));
    if (!reader_body.empty()) write(data / "scripts" / "story" / "Reader_Script.lua", reader_body);
    else write(data / "scripts" / "story" / "Reader_Script.lua",
        "require(\"StoryProbe\")\n"
        "SeenAtLoad = GlobalValue.Get(\"SCORE_MARK\")\n"
        "function Base_Definitions() SeenInBase = GlobalValue.Get(\"SCORE_MARK\"); SeenText = GlobalValue.Get(\"SCORE_TEXT\"); Leak = Score_Private; LeakSibling = Sibling_Loaded end\n"
        "function main() SeenInMain = GlobalValue.Get(\"SCORE_MARK\") end\n");
    if (!constants.empty()) write(data / "xml" / "gameconstants.xml", constants);
    if (!scoring_body.empty()) write(data / "scripts" / "miscellaneous" / "MyScoring.lua", scoring_body);
    if (sibling) write(data / "scripts" / "miscellaneous" / "ScoreSibling.lua", "Sibling_Loaded = 1\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "scoring-" + name; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    std::vector<st::SubPlotDef> subs;
    if (plots) subs.push_back(sub("Reader.xml", "Reader_Script", {}));
    auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    return {std::move(content), std::move(subs)};
}
constexpr std::string_view scoring_constants = "<GameConstants><Game_Scoring_Script_Name>MyScoring</Game_Scoring_Script_Name></GameConstants>";
constexpr std::string_view scoring_module =
    "require(\"ScoreSibling\")\n"
    "Score_Private = 5\n"
    "function Base_Definitions() GlobalValue.Set(\"SCORE_MARK\", 7); GlobalValue.Set(\"SCORE_TEXT\", \"mod\"); Scoring_Only = 1 end\n"
    "function main() GlobalValue.Set(\"SCORE_MAIN_RAN\", 1) end\n";

std::optional<std::uint64_t> number_of(auth::ScriptScheduler& scripts, std::uint64_t instance, std::string_view name) {
    const auto value = take(scripts.read_global(instance, name));
    const auto* n = value ? std::get_if<eawr::script::numeric::LuaNumber>(&value->data) : nullptr;
    return n ? std::optional(n->repr) : std::nullopt;
}
bool nil_global(auth::ScriptScheduler& scripts, std::uint64_t instance, std::string_view name) {
    const auto value = take(scripts.read_global(instance, name));
    return !value || std::holds_alternative<std::monostate>(value->data);
}
const auto n7 = eawr::script::numeric::LuaNumber(7).repr;
const auto n11 = eawr::script::numeric::LuaNumber(11).repr;
const auto n9 = eawr::script::numeric::LuaNumber(9).repr;

// #8532: the scoring module's Galactic mode-start event runs after its definitions, with the campaign's name; what its handler
// publishes through GlobalValue.Set is a starting value too. No campaign name: the event does not run.
void scoring_mode_start(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    auth::SessionConfig config;
    config.seed = 78; config.galactic_clock = true; config.tick_duration = {1, 30};
    const std::string module =
        "function Base_Definitions() GlobalValue.Set(\"BASE_MARK\", 1) end\n"
        "function Game_Mode_Starting_Event(mode, map)\n"
        "  if StringCompare(mode, \"GALACTIC\") then GlobalValue.Set(\"MODE_MAP\", tostring(map)) else GlobalValue.Set(\"WRONG_MODE\", 1) end\n"
        "end\n";
    const auto named = scoring_fixture(root, "mode-named", std::string(scoring_constants), module);
    cpn::GalacticStoryPlayers players;
    players.campaign_name = "Test_Campaign";
    take(cpn::create_galactic_story_scheduler(*named.content, config, false, players));
    const auto found = named.content->initial_globals().find("MODE_MAP");
    expect(named.content->scoring_notes().empty() && found != named.content->initial_globals().end()
        && std::get_if<std::string>(&found->second.data) && *std::get_if<std::string>(&found->second.data) == "TEST_CAMPAIGN"
        && named.content->initial_globals().contains("BASE_MARK") && !named.content->initial_globals().contains("WRONG_MODE"),
        "the scoring module's Galactic mode start publishes the campaign name, upper case as the engine passes it, next to the definitions' values");
    const auto unnamed = scoring_fixture(root, "mode-unnamed", std::string(scoring_constants), module);
    take(cpn::create_galactic_story_scheduler(*unnamed.content, config, false, {}));
    expect(unnamed.content->initial_globals().contains("BASE_MARK") && !unnamed.content->initial_globals().contains("MODE_MAP"),
        "without a campaign name only the definitions run");
    const auto with_planets = scoring_fixture(root, "mode-planets", std::string(scoring_constants),
        "function Base_Definitions() end\n"
        "function Game_Mode_Starting_Event() GlobalValue.Set('PLANET_COUNT', table.getn(FindPlanet.Get_All_Planets())) end\n",
        false, "Seen = GlobalValue.Get('PLANET_COUNT')\nfunction Base_Definitions() end\nfunction main() end\n");
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy({})));
    const auto snapshot = world.snapshot();
    take(cpn::create_galactic_story_scheduler(*with_planets.content, config, false, players, [snapshot] { return snapshot; }));
    expect(with_planets.content->scoring_notes().empty() && with_planets.content->initial_globals().contains("PLANET_COUNT"),
        "WGEP-132: scoring mode start can inspect the loaded galaxy before plot startup");
    auto seed = std::make_shared<std::map<std::string, auth::Value>>();
    std::shared_ptr<const gc::GalacticSnapshot> attached;
    auto deferred = take(cpn::create_galactic_story_scheduler(*with_planets.content, config, false, players,
        [&attached] { return attached; }, {}, {}, seed));
    attached = snapshot;
    with_planets.content->evaluate_scoring_definitions(config, false, players, [&attached] { return attached; });
    *seed = with_planets.content->initial_globals();
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(deferred, *with_planets.content, notes, players.campaign_name));
    expect(notes.empty() && seed->contains("PLANET_COUNT") && number_of(deferred, with_planets.content->entries()[0].instance, "Seen"),
        "the deferred startup seed is evaluated after the galaxy attaches and before plots load");
}

// #9324: the scoring module lives in the campaign story scheduler as one resident instance (the engine calls its handlers by name for
// the whole campaign: Reset_Tactical_Stats when an auto-resolve begins). Its globals persist across the calls, a call reads the registry
// as it stands now, every command it issues (not only GlobalValue writes) reaches the service report, and the instance and its state
// round-trip through a save of the scheduler, with no new clock barrier.
void scoring_live_event(const std::filesystem::path& root) {
    auth::SessionConfig config;
    config.seed = 79; config.galactic_clock = true; config.tick_duration = {1, 30};
    const std::string module =
        "N = 0; Order = ''\n"
        "function Base_Definitions() ServiceRate = 0; GlobalValue.Set(\"BASE_MARK\", 1); GlobalValue.Set(\"BASE_COUNT\", (GlobalValue.Get(\"BASE_COUNT\") or 0) + 1) end\n"
        "function main() Order = Order .. 'M'; GlobalValue.Set(\"MAIN_MARK\", 1); while true do coroutine.yield(true) end end\n"
        "function Other() Order = Order .. 'O'; GlobalValue.Set('OTHER_RAN', 1) end\n"
        "function Game_Mode_Starting_Event(mode, map)\n"
        "  Create_Thread('Other')\n"
        "  if StringCompare(mode, \"GALACTIC\") then GlobalValue.Set(\"GAL_MARK\", 1); CampaignGame = 1 end\n"
        "end\n"
        "function Reset_Tactical_Stats() N = N + 1; GlobalValue.Set(\"RESET_COUNT\", N); GlobalValue.Set(\"RESET_OUT\", GlobalValue.Get(\"RESET_SRC\") + 1); GlobalValue.Set(\"RESET_GAL\", CampaignGame)\n"
        "  if N == 2 then Letter_Box_In(0) end end\n"
        "function Galactic_Neutralized_Event(victim, killer) GlobalValue.Set(\"KILLER_TYPE\", killer.Get_Type() == victim and 1 or 0) end\n"
        "function Galactic_Unit_Destroyed_Event(object, killer) Lost = object; GlobalValue.Set('LOST', object.Is_Valid() and object.Get_Owner() ~= killer"
        " and object.Get_Final_Blow_Player() == killer and object.Get_Type() == object.Get_Game_Scoring_Type() and 1 or 0) end\n"
        "function Galactic_Starbase_Level_Change(planet, old, new)"
        " GlobalValue.Set('BASE', old ~= nil and new == nil and planet.Get_Owner() ~= planet.Get_Final_Blow_Player() and 1 or 0) end\n"
        "function Ask_Lost() GlobalValue.Set('LOST_AFTER', Lost.Is_Valid() and 1 or 0) end\n";
    const auto fixture = scoring_fixture(root, "live-event", std::string(scoring_constants), module);
    cpn::GalacticStoryPlayers players;
    players.campaign_name = "Test_Campaign";
    auto source = std::make_shared<int>(4);
    const auto make = [&] {
        return take(cpn::create_galactic_story_scheduler(*fixture.content, config, false, players, {},
            [source](const std::string& key) -> std::optional<auth::Value> {
                if (key == "RESET_SRC") return auth::Value::number(eawr::script::numeric::LuaNumber(*source));
                return std::nullopt;
            }));
    };
    const eawr::sim::InlineExecutor executor;
    const auto serve = [&](auth::ScriptScheduler& scripts) {
        auth::ServiceOptions options; options.time_tick = scripts.completed_tick() + 1;
        return take(scripts.service(executor, options));
    };
    using Writes = std::map<std::string, auth::Value>;
    const auto writes = [](const auth::ServiceReport& report) {
        Writes out;
        for (const auto& command : report.commands)
            if (command.verb == auth::global_value_command && command.arguments.size() == 2)
                if (const auto* name = std::get_if<std::string>(&command.arguments[0].data)) out.insert_or_assign(*name, command.arguments[1]);
        return out;
    };
    const auto number = [](const Writes& map, const char* key) -> std::optional<std::uint64_t> {
        const auto found = map.find(key);
        const auto* value = found == map.end() ? nullptr : std::get_if<eawr::script::numeric::LuaNumber>(&found->second.data);
        return value ? std::optional(value->repr) : std::nullopt;
    };
    const auto lua = [](int value) { return eawr::script::numeric::LuaNumber(value).repr; };
    std::uint64_t sequence = 0;
    const auto call = [&](auth::ScriptScheduler& scripts, const char* event) {
        take(cpn::submit_galactic_scoring_call(scripts, *fixture.content, event, {}, sequence));
        return serve(scripts);
    };
    auto scripts = make();
    expect(!fixture.content->initial_globals().contains("OTHER_RAN"),
        "a thread created by mode start is not pumped in the definitions sandbox");
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(scripts, *fixture.content, notes, players.campaign_name));
    expect(notes.empty() && fixture.content->scoring_instance() != 0, "the scoring script starts as a resident instance of the story scheduler");
    const auto started = writes(serve(scripts));
    expect(number(started, "BASE_MARK") == lua(1) && number(started, "GAL_MARK") == lua(1)
        && number(started, "MAIN_MARK") == lua(1) && number(started, "BASE_COUNT") == lua(1)
        && number(started, "OTHER_RAN") == lua(1),
        "its definitions, Galactic mode start and main run in the campaign's own scheduler");
    const auto slots = take(scripts.thread_slots(fixture.content->scoring_instance()));
    expect(std::any_of(slots.begin(), slots.end(), [](bool live) { return live; }), "the scoring main remains live");
    const auto order = take(scripts.read_global(fixture.content->scoring_instance(), "Order"));
    expect(order && std::get_if<std::string>(&order->data) && *std::get_if<std::string>(&order->data) == "MO",
        "the scoring main thread is created before threads from mode start");
    const auto first = writes(call(scripts, "Reset_Tactical_Stats"));
    *source = 10;
    const auto saved = take(scripts.save());
    const auto clock = scripts.completed_tick();
    const auto second_report = call(scripts, "Reset_Tactical_Stats");
    const auto second = writes(second_report);
    expect(first.size() == 3 && number(first, "RESET_COUNT") == lua(1) && number(first, "RESET_OUT") == lua(5)
        && second.size() == 3 && number(second, "RESET_COUNT") == lua(2) && number(second, "RESET_OUT") == lua(11),
        "the reset runs on the one live instance: its globals persist across calls and it reads the registry at each call");
    expect(number(first, "RESET_GAL") == lua(1), "the reset sees the state the module built at the Galactic mode start");
    expect(std::any_of(second_report.commands.begin(), second_report.commands.end(), [](const auto& command) {
        return command.verb != auth::global_value_command; }), "a command of the reset that is not a GlobalValue write reaches the service report");
    expect(writes(call(scripts, "No_Such_Handler")).empty(), "a handler the module does not define writes nothing");
    {
        // WGCH-94: the neutralizer outlives its unit as a handle that answers its type.
        take(cpn::submit_galactic_scoring_call(scripts, *fixture.content, "Galactic_Neutralized_Event",
            {auth::Value{auth::Handle{eawr::script::foc::handle_type, 70}},
                auth::Value{auth::Handle{cpn::handle_story_neutralizer, 1, 70}}}, sequence));
        expect(number(writes(serve(scripts)), "KILLER_TYPE") == lua(1), "the neutralizer handle answers Get_Type");
    }
    {
        // #12096 (WGP-104, WGEP-131): a call says what its objects were when the engine raised it, also after a save while it waits.
        // This host reads no galaxy, so nothing else can answer. Afterwards the destroyed object is no valid object.
        const auto object = [](const std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
        const auto type = auth::Value{auth::Handle{eawr::script::foc::handle_type, 70}};
        const auto player = auth::Value{auth::Handle{eawr::script::foc::handle_player, 1}};
        const std::vector<cpn::ScoringCallFact> lost{{500, 2, 1, 70}}, base{{9, 2, 1, 0}};
        take(cpn::submit_galactic_scoring_call(scripts, *fixture.content, "Galactic_Unit_Destroyed_Event", {object(500), player}, sequence, lost));
        take(cpn::submit_galactic_scoring_call(scripts, *fixture.content, "Galactic_Starbase_Level_Change", {object(9), type}, sequence, base));
        auto waiting = make();
        take(waiting.load(take(scripts.save())));
        for (auto* host : {&scripts, &waiting}) {
            const auto told = writes(serve(*host));
            expect(number(told, "LOST") == lua(1), "a destroyed object answers its owner, type and killer during the call");
            expect(number(told, "BASE") == lua(1), "a planet that lost its star base answers its owner and killer of that moment");
        }
        expect(number(writes(call(scripts, "Ask_Lost")), "LOST_AFTER") == lua(0), "after the call the destroyed object is not valid");
    }
    expect(number(writes(call(scripts, "Reset_Tactical_Stats")), "RESET_COUNT") == lua(3), "and the instance is still alive after it");

    // A save taken after the first reset, restored into a scheduler made the same way: the second reset counts on from the saved state.
    auto restored = make();
    take(restored.load(saved));
    expect(restored.completed_tick() == clock, "restoring the scoring instance moves no clock barrier");
    sequence = 0;
    take(cpn::submit_galactic_scoring_call(restored, *fixture.content, "Reset_Tactical_Stats", {}, sequence));
    const auto again = writes(serve(restored));
    expect(number(again, "RESET_COUNT") == lua(2) && number(again, "RESET_OUT") == lua(11),
        "a reset after a save and restore continues the saved scoring state (1, save, restore, 2)");

    // A save taken with the reset queued and not yet served (mid-solve): the restored instance runs it once, never twice.
    take(cpn::submit_galactic_scoring_call(scripts, *fixture.content, "Reset_Tactical_Stats", {}, sequence));
    const auto pending = take(scripts.save());
    expect(number(writes(serve(scripts)), "RESET_COUNT") == lua(4), "the queued reset runs in the next service of the original scheduler");
    auto resumed = make();
    take(resumed.load(pending));
    expect(number(writes(serve(resumed)), "RESET_COUNT") == lua(4), "a save with the reset pending, restored, runs it once");
    expect(writes(serve(resumed)).empty(), "and the next service runs no second reset");
}

// #9324 (review r3): a campaign that names a scoring script but no plot Lua still loads, creates the story scheduler, starts the
// scoring instance and runs the reset: 1 then 2.
void scoring_only_campaign(const std::filesystem::path& root) {
    auth::SessionConfig config;
    config.seed = 80; config.galactic_clock = true; config.tick_duration = {1, 30};
    const std::string module =
        "N = 0\n"
        "function Base_Definitions() ServiceRate = 0 end\n"
        "function main() while true do coroutine.yield(true) end end\n"
        "function Reset_Tactical_Stats() N = N + 1; GlobalValue.Set(\"RESET_COUNT\", N) end\n";
    const auto fixture = scoring_fixture(root, "scoring-only", std::string(scoring_constants), module, true, {}, false);
    expect(fixture.subs.empty() && fixture.content->entries().empty() && fixture.content->runs_scripts()
        && fixture.content->scoring_instance() != 0, "a scoring module with no plot Lua is still pinned and has its instance");
    cpn::GalacticStoryPlayers players;
    players.campaign_name = "Test_Campaign";
    auto scripts = take(cpn::create_galactic_story_scheduler(*fixture.content, config, false, players));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(scripts, *fixture.content, notes, players.campaign_name));
    const eawr::sim::InlineExecutor executor;
    const auto serve = [&] {
        auth::ServiceOptions options; options.time_tick = scripts.completed_tick() + 1;
        return take(scripts.service(executor, options));
    };
    serve();
    std::uint64_t sequence = 0;
    const auto count = [&] {
        take(cpn::submit_galactic_scoring_call(scripts, *fixture.content, "Reset_Tactical_Stats", {}, sequence));
        const auto report = serve();
        for (const auto& command : report.commands)
            if (command.verb == auth::global_value_command && command.arguments.size() == 2)
                if (const auto* n = std::get_if<eawr::script::numeric::LuaNumber>(&command.arguments[1].data)) return n->repr;
        return std::uint64_t{};
    };
    const auto one = count();
    const auto two = count();
    expect(notes.empty() && one == eawr::script::numeric::LuaNumber(1).repr && two == eawr::script::numeric::LuaNumber(2).repr,
        "a campaign with a scoring script and no plot Lua runs the reset on its resident instance: 1 then 2");
}

void scoring_definitions(const std::filesystem::path& root) {
    auth::SessionConfig config;
    config.seed = 77; config.galactic_clock = true; config.tick_duration = {1, 30};
    const auto fixture = scoring_fixture(root, "scored", std::string(scoring_constants), std::string(scoring_module));
    const auto& content = fixture.content;
    expect(content->notes().empty() && content->entries().size() == 1 && content->initial_globals().empty(),
        "loading pins the scoring module and runs nothing: no value yet, no note, the plot's entry unchanged");
    const auto run = [&](const eawr::sim::PartitionExecutor& executor, auth::GlobalValueReader globals = {}) {
        auto scripts = take(cpn::create_galactic_story_scheduler(*content, config, false, {}, {}, std::move(globals)));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(scripts, *content, notes));
        expect(notes.empty(), "the plot's script starts although it reads the scoring definitions' value while its chunk loads");
        auth::ServiceOptions options; options.time_tick = 1;
        take(scripts.service(executor, options));
        return scripts;
    };
    const eawr::sim::InlineExecutor inline_executor;
    auto scripts = run(inline_executor);
    expect(content->notes().empty() && content->entries().size() == 1 && content->initial_globals().size() == 2,
        "the named scoring module's definitions ran once when the scheduler was made: two values, no note");
    const auto mark = content->initial_globals().find("SCORE_MARK");
    expect(mark != content->initial_globals().end() && std::get_if<eawr::script::numeric::LuaNumber>(&mark->second.data)
        && std::get_if<eawr::script::numeric::LuaNumber>(&mark->second.data)->repr == n7,
        "a number the definitions set is kept as it was set");
    expect(!content->initial_globals().contains("SCORE_MAIN_RAN"), "the scoring module's main is not started (#7075)");

    const auto instance = content->find("Reader.xml")->instance;
    const auto text = take(scripts.read_global(instance, "SeenText"));
    expect(number_of(scripts, instance, "SeenAtLoad") == n7 && number_of(scripts, instance, "SeenInBase") == n7
        && number_of(scripts, instance, "SeenInMain") == n7 && text && std::get_if<std::string>(&text->data)
        && *std::get_if<std::string>(&text->data) == "mod",
        "the scoring definitions' values are visible to a plot script in the same fresh-load pass: its chunk, its Base_Definitions and its main");
    expect(nil_global(scripts, instance, "Leak") && nil_global(scripts, instance, "LeakSibling"),
        "the scoring module's own globals and the modules it required stay out of the plot's environment");
    const auto running = scripts.instances();
    expect(running == std::vector<std::uint64_t>{content->scoring_instance(), instance},
        "the scoring module is one resident instance of the story scheduler (#9324), next to the plot's");

    // A value the registry already holds replaces the definitions' starting value.
    auto replaced = run(inline_executor, [](const std::string& key) -> std::optional<auth::Value> {
        if (key == "SCORE_MARK") return auth::Value::number(eawr::script::numeric::LuaNumber(11));
        return std::nullopt;
    });
    expect(number_of(replaced, instance, "SeenAtLoad") == n11 && number_of(replaced, instance, "SeenInMain") == n11
        && !nil_global(replaced, instance, "SeenText"), "a registry value wins over the scoring definitions' starting value; a key it lacks keeps the starting one");

    // 1/2/4/8 workers and a save/restore into a fresh scheduler of the same content.
    std::string reference;
    for (const std::size_t workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        auto one = run(threaded);
        const auto hash = take(one.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "the scored story scheduler is equal on " + std::to_string(workers) + " workers");
    }
    const auto saved = take(scripts.save());
    auto reloaded = take(cpn::create_galactic_story_scheduler(*content, config));
    take(reloaded.load(saved));
    expect(take(reloaded.state_hash()) == take(scripts.state_hash()), "a restored story scheduler has the saved state");
    auth::ServiceOptions next; next.time_tick = 2;
    take(scripts.service(inline_executor, next)); take(reloaded.service(inline_executor, next));
    expect(take(reloaded.state_hash()) == take(scripts.state_hash()) && number_of(reloaded, instance, "SeenInMain") == n7,
        "the restored scheduler services like the original and its plot keeps what it read");

    // No constant, or a constant naming a module the data does not author: nothing runs, nothing changes (same identity as no scoring at all).
    const auto plain = scoring_fixture(root, "plain", "", "");
    const auto unauthored = scoring_fixture(root, "unauthored", std::string(scoring_constants), "");
    const auto made = [&](const ScoringFixture& f) { take(cpn::create_galactic_story_scheduler(*f.content, config)); };
    made(plain); made(unauthored);
    expect(plain.content->initial_globals().empty() && plain.content->scoring_notes().empty() && unauthored.content->initial_globals().empty()
        && unauthored.content->scoring_notes().empty() && plain.content->fingerprint() == unauthored.content->fingerprint(),
        "no scoring module, or one the data does not author: no starting values, no note, the content identity is the same");
    expect(plain.content->fingerprint() != content->fingerprint(), "a pinned scoring module is part of the content identity");

    // A module that sets nothing starts nothing (its bytes are still part of the identity: it runs at every start).
    const auto silent = scoring_fixture(root, "silent", std::string(scoring_constants), "function Base_Definitions() Quiet = 1 end\n");
    made(silent);
    expect(silent.content->initial_globals().empty() && silent.content->scoring_notes().empty(), "a scoring module that sets no global starts no value");

    // The definitions look up the campaign's object types (a mod's MOD_ID comes from a dummy type), so the values depend on the players handed to the factory.
    const auto typed = scoring_fixture(root, "typed", std::string(scoring_constants),
        "function Base_Definitions() local d = Find_Object_Type(\"Mod_Dummy\"); if d then GlobalValue.Set(\"MOD_ID\", \"mymod\") else GlobalValue.Set(\"MOD_ID\", nil) end end\n");
    made(typed);
    expect(typed.content->initial_globals().empty() && typed.content->scoring_notes().empty(), "a type the campaign lacks leaves the value unset: a nil write starts nothing");
    cpn::GalacticStoryPlayers with_types;
    with_types.types = {{"MOD_DUMMY", 5}};
    take(cpn::create_galactic_story_scheduler(*typed.content, config, false, with_types));
    const auto owner = typed.content->initial_globals().find("MOD_ID");
    expect(owner != typed.content->initial_globals().end() && std::get_if<std::string>(&owner->second.data)
        && *std::get_if<std::string>(&owner->second.data) == "mymod", "the definitions find the campaign's dummy type and set the mod's identity");

    // A fault in the definitions is a named note, never an abort; the plots start as before.
    const auto broken = scoring_fixture(root, "broken", std::string(scoring_constants), "function Base_Definitions() Find_Hint(\"x\") end\n");
    made(broken);
    bool named = false;
    for (const auto& note : broken.content->scoring_notes()) named = named || note.find("scoring definitions: data/scripts/miscellaneous/myscoring.lua") != std::string::npos;
    expect(named && broken.content->initial_globals().empty() && broken.content->entries().size() == 1,
        "a scoring module whose definitions fault is listed by name and sets nothing; the plot's entry is unchanged");
    const auto bad_name = scoring_fixture(root, "badname", "<GameConstants><Game_Scoring_Script_Name>../x</Game_Scoring_Script_Name></GameConstants>", "");
    expect(bad_name.content->initial_globals().empty() && !bad_name.content->notes().empty(),
        "a constant that is not a module name is listed and runs nothing");
}

// GC review of #7100: a restore builds a new scheduler and so runs the scoring definitions again; what they set must never overwrite a
// registry value a plot changed before the save. The registry here is the host's: a map the test fills from the plot's GlobalValue.Set commands.
void scoring_restore(const std::filesystem::path& root) {
    auth::SessionConfig config;
    config.seed = 77; config.galactic_clock = true; config.tick_duration = {1, 30};
    const auto fixture = scoring_fixture(root, "restore", std::string(scoring_constants), std::string(scoring_module),
        true, "require(\"StoryProbe\")\nfunction main() GlobalValue.Set(\"SCORE_MARK\", 9) end\nfunction Probe_Read() Seen = GlobalValue.Get(\"SCORE_MARK\") end\n");
    const auto& content = fixture.content;
    std::map<std::string, auth::Value> registry;
    const auto reader = [&registry](const std::string& key) -> std::optional<auth::Value> {
        const auto found = registry.find(key);
        return found == registry.end() ? std::nullopt : std::optional<auth::Value>(found->second);
    };
    const auto apply = [&registry](const auth::ServiceReport& report) {
        for (const auto& command : report.commands) {
            if (command.verb != auth::global_value_command || command.arguments.size() != 2) continue;
            const auto* name = std::get_if<std::string>(&command.arguments[0].data);
            if (name) registry.insert_or_assign(*name, command.arguments[1]);
        }
    };
    const eawr::sim::InlineExecutor executor;
    auto before = take(cpn::create_galactic_story_scheduler(*content, config, false, {}, {}, reader));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(before, *content, notes));
    auth::ServiceOptions options; options.time_tick = 1;
    apply(take(before.service(executor, options)));
    const auto instance = content->find("Reader.xml")->instance;
    const auto mark = registry.find("SCORE_MARK");
    expect(notes.empty() && mark != registry.end() && std::get_if<eawr::script::numeric::LuaNumber>(&mark->second.data)
        && std::get_if<eawr::script::numeric::LuaNumber>(&mark->second.data)->repr == n9,
        "the plot changed SCORE_MARK from the definitions' 7 to 9 in the registry");
    const auto read = [&](auth::ScriptScheduler& scripts, std::uint64_t tick, std::uint64_t sequence) {
        auth::ScriptEvent event;
        event.key = {tick, auth::first_simulation_producer, instance, sequence};
        event.target = instance; event.kind = auth::ScriptEvent::Kind::call; event.name = "Probe_Read";
        take(scripts.submit_event(std::move(event)));
        auth::ServiceOptions step; step.time_tick = tick;
        apply(take(scripts.service(executor, step)));
        return number_of(scripts, instance, "Seen");
    };
    expect(read(before, 2, 100) == n9, "before the save the plot reads its own value");
    const auto saved = take(before.save());

    // The restore: a new scheduler (its definitions run again), the saved scripts, the host's saved registry.
    auto after = take(cpn::create_galactic_story_scheduler(*content, config, false, {}, {}, reader));
    take(after.load(saved));
    const auto start = content->initial_globals().find("SCORE_MARK");
    expect(start != content->initial_globals().end() && std::get_if<eawr::script::numeric::LuaNumber>(&start->second.data)
        && std::get_if<eawr::script::numeric::LuaNumber>(&start->second.data)->repr == n7,
        "the restore ran the definitions again and they still start SCORE_MARK at 7");
    expect(read(after, 3, 101) == n9, "the restored registry's 9 wins over the re-run definitions' 7");

    // A key the registry lacks answers the starting value, as at a fresh start.
    registry.erase("SCORE_MARK");
    expect(read(after, 4, 102) == n7, "a key the registry lacks answers the starting value");
}

void pending_call_checkpoint(const std::filesystem::path& root) {
    namespace cp = eawr::checkpoint;
    namespace gc = eawr::sim::galactic;
    const auto data = root / "pending-call" / "loose";
    write(data / "scripts" / "story" / "Checkpoint_Probe.lua", std::string(library));
    eawr::vfs::MountSpec mount; mount.layer_id = "pending-call"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    auto repeat = start_event("Repeat"); repeat.perpetual = true;
    const std::vector<st::SubPlotDef> subs{sub("Pending.xml", "Checkpoint_Probe", {repeat})};
    const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    const auto setup = gc::synthetic_galaxy(shape);
    const auto ids = cp::game_identities(setup);
    const auto config = story_config(setup.seed);
    const auto schedulers = [&]() {
        return cp::GameLoadOptions::GalacticSchedulers{
            take(auth::ScriptScheduler::create(config, {})), take(cpn::create_galactic_story_scheduler(*content, config))};
    };
    const auto configure = [&](cpn::GameSession& game) {
        game.bind_story_scripts(content);
        return game.install_story({}, {{1, "plot.xml"}}, subs);
    };
    const auto hits = [&](cpn::GameSession& game) {
        const auto value = take(game.galactic_scripts()->story_scheduler().read_global(content->find("Pending.xml")->instance, "Hits"));
        const auto* n = value ? std::get_if<eawr::script::numeric::LuaNumber>(&value->data) : nullptr;
        return n ? static_cast<std::int64_t>(static_cast<std::int32_t>(*n)) : -1;
    };
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(cpn::GameSession::create(setup));
        take(configure(game));
        auto fresh = schedulers();
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(fresh.second, *content, notes));
        take(game.install_galactic_scripts(std::move(fresh.first), std::move(fresh.second)));
        take(game.step(executor));
        expect(hits(game) == 0, "the first plot callback is pending until the next script service");
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        cp::GameLoadOptions options;
        options.configure_session = configure;
        options.galactic_scripts = [&]() { return eawr::core::Result<cp::GameLoadOptions::GalacticSchedulers>::success(schedulers()); };
        auto restored = take(cp::load_game_checkpoint(saved, ids, options, executor));
        expect(take(cp::save_game_checkpoint(restored.session, ids)) == saved,
            "the pending call and its owner sequence round-trip byte for byte");
        galactic_test::mark_saved(game);
        for (int tick = 0; tick < 3; ++tick) {
            take(game.step(executor)); take(restored.session.step(executor));
            expect(hits(game) == tick + 1 && hits(restored.session) == hits(game), "pending and subsequent callbacks execute once after restore");
            expect(game.state_sha256() == restored.session.state_sha256(), "restored callback event keys preserve the session digest");
        }
        const auto hash = take(game.galactic_scripts()->story_scheduler().state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "pending story calls restore equally on every worker count");
    }
}

// RGC-192: a sample consumes exactly the same 15-bit step as no-argument GameRandom (which draws a word of 32767 again; this
// seed has none in these draws).
void distribution_draw_bits(const std::filesystem::path& root) {
    auto draws = run_scripted(root, "draw_words", R"LUA(
function main()
    Picks = ""
    for i = 1, 128 do
        local word = GameRandom()
        if word <= 16383 then Picks = Picks .. "a" else Picks = Picks .. "b" end
    end
    Next = GameRandom()
end
)LUA");
    auto samples = run_scripted(root, "draw_samples", R"LUA(
function main()
    local list = DiscreteDistribution.Create()
    list.Insert("a", 1) list.Insert("b", 1)
    Picks = ""
    for i = 1, 128 do Picks = Picks .. list.Sample() end
    Next = GameRandom()
end
)LUA");
    const auto expected = take(draws.scripts.read_global(draws.instance, "Picks"));
    const auto actual = take(samples.scripts.read_global(samples.instance, "Picks"));
    const auto* expected_text = expected ? std::get_if<std::string>(&expected->data) : nullptr;
    const auto* actual_text = actual ? std::get_if<std::string>(&actual->data) : nullptr;
    expect(expected_text && actual_text && *expected_text == *actual_text,
        "RGC-192 equal-weight samples use the same draw bits as GameRandom");
    expect(integer_global(draws, "Next") == integer_global(samples, "Next"), "each non-empty sample consumes exactly one game word");
}

// RGC-190..194: the weighted list. Synthetic values only.
void distribution_contract(const std::filesystem::path& root) {
    auto run = run_scripted(root, "dist", R"LUA(
function main()
    local a = DiscreteDistribution.Create(1, 2, 3)
    local b = DiscreteDistribution.Create()
    a.Insert("x", 1)
    Independent = (b.Sample() == nil) and (a.Sample() == "x")

    local c = DiscreteDistribution.Create()
    local o = {}
    local ok1 = pcall(c.Insert, o)
    local ok2 = pcall(c.Insert, o, "w")
    local ok3 = pcall(c.Insert, o, 1, 2)
    Bad_Calls_Rejected = (not ok1) and (not ok2) and (not ok3) and (c.Sample() == nil)

    local d = DiscreteDistribution.Create()
    local keep = {}
    d.Insert({}, 0)
    d.Insert({}, -3)
    d.Insert({}, 0 / 0)
    d.Insert(keep, 2)
    Only_Valid_Stored = true
    for i = 1, 20 do
        if d.Sample() ~= keep then Only_Valid_Stored = false end
    end

    local e = DiscreteDistribution.Create()
    e.Insert("a", 1)
    e.Insert("b", 3)
    A_Count = 0
    for i = 1, 400 do
        if e.Sample() == "a" then A_Count = A_Count + 1 end
    end

    local f = DiscreteDistribution.Create()
    f.Insert("t", 1)
    f.Insert("t", 1)
    f.Insert("u", 2)
    T_Count = 0
    for i = 1, 400 do
        if f.Sample() == "t" then T_Count = T_Count + 1 end
    end
    Done = true
end
)LUA");
    expect(count_code(run.first, auth::codes::script_error) == 0 && count_code(run.first, auth::codes::missing_api) == 0, "the distribution script runs without a script fault");
    expect(flag_global(run, "Done"), "the distribution script ran to its end");
    expect(flag_global(run, "Independent"), "RGC-190 two lists share nothing; RGC-193 an empty list samples nothing");
    expect(flag_global(run, "Bad_Calls_Rejected"), "RGC-191 Insert with one, a non-number weight or three arguments is an error and stores nothing");
    expect(flag_global(run, "Only_Valid_Stored"), "RGC-191/192 zero, negative and NaN weights store nothing; Sample returns the very object inserted");
    const auto a_count = integer_global(run, "A_Count");
    expect(a_count > 50 && a_count < 150, "RGC-192 weights 1 and 3 pick the first about a quarter of the time (" + std::to_string(a_count) + " of 400)");
    const auto t_count = integer_global(run, "T_Count");
    expect(t_count > 130 && t_count < 270, "RGC-191 equal values inserted twice are two entries whose weights add, half the total (" + std::to_string(t_count) + " of 400)");
}

// NEW-L22: the debug sinks have no effect and fault nothing.
void debug_sinks(const std::filesystem::path& root) {
    auto run = run_scripted(root, "sinks", "function main()\n_ScriptMessage(\"a\")\n_OuputDebug(\"b\")\n_CustomScriptMessage(\"f\", \"c\")\n_MessagePopup(\"d\")\nObject = nil\nTarget = nil\nBudget = nil\nFreeStore = nil\nPlayerObject = nil\nDone = true\nend\n");
    expect(flag_global(run, "Done") && count_code(run.first, auth::codes::script_error) == 0 && count_code(run.first, auth::codes::missing_api) == 0,
        "the debug sinks run without effect or fault");
    // GOL-20: the stock library's ScriptError sends its message through _ScriptMessage, then concatenates the text
    // DumpCallStack() answers. The call answers a string (the concatenation would fault on nil), and the message is reported
    // once as a diagnostic of the instance; a DumpCallStack with no message before it reports nothing.
    auto errored = run_scripted(root, "script_error",
        "function main()\n_ScriptMessage(\"first\")\n_ScriptMessage(\"Planet table is empty\")\nStack = DumpCallStack()\n"
        "Joined = Stack .. \"\\n\"\nAgain = DumpCallStack()\nDone = true\nend\n");
    int named = 0;
    for (const auto& diagnostic : errored.first.diagnostics)
        if (diagnostic.code == std::string(auth::codes::script_error) && diagnostic.message == "ScriptError: Planet table is empty") ++named;
    expect(flag_global(errored, "Done") && named == 1 && errored.first.diagnostics.size() == 1,
        "DumpCallStack answers text and reports the last _ScriptMessage once; a second call without a message reports nothing");
}

// RGC-192..196: which stream every call draws from, told by where the game stream stands after it.
void random_streams(const std::filesystem::path& root) {
    const auto probe = [&](const std::string& name, const std::string& before, bool multiplayer = false) {
        auto run = run_scripted(root, name, "function main()\n" + before + "\nProbe = GameRandom(1, 30000)\nSeven = GameRandom.Free_Random(7, 7)\nend\n", multiplayer);
        expect(count_code(run.first, auth::codes::script_error) == 0, name + " runs without a script error");
        return std::pair(integer_global(run, "Probe"), integer_global(run, "Seven"));
    };
    const auto base = probe("base", "");
    expect(base.first >= 1 && base.first <= 30000, "GameRandom stays inside its range");
    expect(base.second == 7, "RGC-195 equal bounds return the bound");
    expect(probe("again", "").first == base.first, "the same start draws the same numbers");
    expect(probe("empty", "DiscreteDistribution.Create().Sample()").first == base.first, "RGC-193 sampling an empty list draws nothing");
    expect(probe("one", "local l = DiscreteDistribution.Create() l.Insert(1, 5) l.Sample()").first != base.first,
        "RGC-192/194 a sample of a one-entry list still takes a draw of the game stream");
    expect(probe("free", "GameRandom.Free_Random(500, 750)").first == base.first,
        "RGC-195 the free stream is separate: a free draw leaves the game stream where it was");
    expect(probe("free_none", "GameRandom.Free_Random()").first != base.first, "RGC-195 the no-argument form draws from the game stream");
    expect(probe("float", "GameRandom.Get_Float()").first != base.first, "L-54 Get_Float takes a draw of the game stream");
    expect(probe("float_equal", "GameRandom.Get_Float(2, 2)").first == base.first, "L-54 Get_Float with equal bounds draws nothing");
    std::optional<std::int64_t> whole_high;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        auto whole = run_scripted(root, "no_argument", R"LUA(
function main()
    Outside = 0
    High = 0
    for i = 1, 400 do
        local value = GameRandom()
        if value < 0 or value > 32766 then Outside = Outside + 1 end
        if value > High then High = value end
    end
end
)LUA", false, 4242, threaded);
        const auto high = integer_global(whole, "High");
        if (!whole_high) whole_high = high;
        expect(integer_global(whole, "Outside") == 0 && high > 255 && high == *whole_high,
            "RGC-198 GameRandom without arguments answers 0 to 32766, equal on 1/2/4/8 workers");
    }
    // A stream whose first word is 32767 (a seed searched here): the draw without arguments answers from the second word, for
    // Free_Random and a first argument that is no number too, and the next draw takes the third.
    {
        const auto shape = run_scripted(root, "repeat_id", "function main() end\n");
        const auto top = [id = shape.instance, tick = shape.first.tick](std::uint64_t seed, std::uint64_t index) { return auth::random_word(seed, tick, id, index) >> 49U; };
        std::uint64_t seed = 1;
        while (seed < 10'000'000 && !(top(seed, 0) == 32767 && top(seed, 1) != 32767 && top(seed, 2) != 32767)) ++seed;
        expect(top(seed, 0) == 32767 && top(seed, 1) != 32767, "RGC-198 a stream that starts with 32767 is found");
        for (const std::string call : {"GameRandom()", "GameRandom.Free_Random()", "GameRandom(\"x\", 9)"}) {
            auto run = run_scripted(root, "repeat", "function main() First = " + call + " Next = GameRandom() end\n", false, seed);
            expect(integer_global(run, "First") == static_cast<std::int64_t>(top(seed, 1))
                && integer_global(run, "Next") == static_cast<std::int64_t>(top(seed, 2)), "RGC-198 a word of 32767 is drawn again: " + call);
            expect(run.first.diagnostics.size() == (call.find("()") == std::string::npos ? 1U : 0U),
                "RGC-195/198 the default span is cut without a report: " + call);
        }
    }
    // RGC-195: a first argument that is no number leaves Free_Random on its own stream, the free one in single player and the game
    // stream in multiplayer; only the call without any argument takes the game stream in both.
    // L-54: Get_Float with a first argument that is no number draws 0 to 1 whatever follows, with a second one 0 to the first.
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        for (const bool multiplayer : {false, true}) {
            auto run = run_scripted(root, "bad_first", R"LUA(
function main()
    Text = GameRandom.Free_Random("x", 9)
    Nil = GameRandom.Free_Random(nil)
    Flag = GameRandom.Free_Random(false)
    None = GameRandom.Free_Random()
    Free = GameRandom.Free_Random(0, 32766)
    Next = GameRandom(0, 32766)
end
)LUA", multiplayer, 4242, threaded);
            auth::RandomStream reference(4242, run.first.tick, run.instance);
            const auto draw = [&](const bool free) {
                while (true) {
                    const auto value = static_cast<std::int64_t>((free ? reference.next_free_word() : reference.next_word()) >> 49U);
                    if (value <= 32766) return value;
                }
            };
            for (const auto& [name, free] : {std::pair{"Text", true}, {"Nil", true}, {"Flag", true}, {"None", false}, {"Free", true}, {"Next", false}})
                expect(integer_global(run, name) == draw(free && !multiplayer), std::string("RGC-195/196 the stream of the draw ") + name);
            expect(count_code(run.first, auth::codes::invalid_request) == 3, "RGC-195 each first argument that is no number is reported once");
        }
        auto run = run_scripted(root, "bad_float", R"LUA(
function main()
    Flag = GameRandom.Get_Float(false, 2)
    Text = GameRandom.Get_Float("x", 9)
    Nil = GameRandom.Get_Float(nil)
    Both = GameRandom.Get_Float({}, "y")
    Second = GameRandom.Get_Float(5, "y")
    Next = GameRandom.Get_Float()
end
)LUA", false, 4242, threaded);
        auth::RandomStream reference(4242, run.first.tick, run.instance);
        using Lua = eawr::script::numeric::LuaNumber;
        for (const auto& [name, high] : {std::pair{"Flag", 1}, {"Text", 1}, {"Nil", 1}, {"Both", 1}, {"Second", 5}, {"Next", 1}})
            expect(number_global(run, name) == Lua(high) * Lua(static_cast<std::int64_t>(reference.next_word() >> 49U)) / Lua(32767),
                std::string("L-54 the range and the word of the Get_Float draw ") + name);
        expect(count_code(run.first, auth::codes::invalid_request) == 6, "L-54 each argument that is no number is reported once");
    }
    auto floats = run_scripted(root, "floats", R"LUA(
function main()
    Inside = true
    for i = 1, 60 do
        local unit, one, two = GameRandom.Get_Float(), GameRandom.Get_Float(4), GameRandom.Get_Float(3, 2)
        if unit < 0 or unit > 1 or one < 0 or one > 4 or two < 2 or two > 3 then Inside = false end
    end
    Equal = GameRandom.Get_Float(5, 5) == 5
end
)LUA");
    expect(count_code(floats.first, auth::codes::script_error) == 0 && flag_global(floats, "Inside") && flag_global(floats, "Equal"),
        "L-54 Get_Float answers inside [0, 1], [0, n] and [a, b]");

    auto range = run_scripted(root, "range", R"LUA(
function main()
    Low = 1000000
    High = -1
    for i = 1, 60 do
        local v = GameRandom.Free_Random(500, 750)
        local w = GameRandom.Free_Random(750, 500)
        if v < Low then Low = v end
        if w < Low then Low = w end
        if v > High then High = v end
        if w > High then High = w end
    end
    Whole = GameRandom.Free_Random()
    Bad_First = GameRandom.Free_Random("x", 9)
    Bad_Second = GameRandom.Free_Random(4, "y")
end
)LUA");
    expect(integer_global(range, "Low") >= 500 && integer_global(range, "High") <= 750 && integer_global(range, "High") > integer_global(range, "Low") + 50,
        "RGC-195 Free_Random(a, b) covers a..b in either order");
    expect(integer_global(range, "Whole") >= 0 && integer_global(range, "Whole") <= 32766, "RGC-195 the no-argument draw is 0 to 32766");
    expect(integer_global(range, "Bad_First") >= 0 && integer_global(range, "Bad_First") <= 32766, "a non-number first argument still draws over the default range");
    expect(integer_global(range, "Bad_Second") >= 0 && integer_global(range, "Bad_Second") <= 4, "a non-number second argument still draws over 0..first");
    expect(count_code(range.first, auth::codes::invalid_request) == 2, "RGC-195 each bad argument is reported once");
    expect(range.scripts.retired_instances().empty() && range.first.load_notes.empty(),
        "RGC-195 argument fallback diagnostics do not retire the running story provider");
    expect(count_code(range.first, auth::codes::script_warning) == 0, "single-player Free_Random raises no warning");

    // RGC-196: in a multiplayer game Free_Random warns and is the plain GameRandom call on the game stream.
    auto sp = run_scripted(root, "sp_draw", "function main() Value = GameRandom(500, 750) end\n");
    auto mp = run_scripted(root, "mp_draw", "function main() Value = GameRandom.Free_Random(500, 750) end\n", true);
    auto solo = run_scripted(root, "solo_draw", "function main() Value = GameRandom.Free_Random(500, 750) end\n", false);
    expect(integer_global(mp, "Value") == integer_global(sp, "Value"), "RGC-196 multiplayer Free_Random is GameRandom on the game stream");
    expect(count_code(mp.first, auth::codes::script_warning) == 1, "RGC-196 multiplayer Free_Random raises one warning");
    expect(count_code(solo.first, auth::codes::script_warning) == 0, "single-player Free_Random does not");
    const auto seeded = [&](std::uint64_t seed) {
        auto run = run_scripted(root, "seeded", "function main() Free = GameRandom.Free_Random(1, 30000) Game = GameRandom(1, 30000) end\n", false, seed);
        return std::pair(integer_global(run, "Free"), integer_global(run, "Game"));
    };
    expect(seeded(1).first != seeded(2).first && seeded(1).second != seeded(2).second && seeded(1) == seeded(1),
        "RGC-197a each game seed rolls its own free and game numbers, and the same seed repeats them");

    // RGC-195: only the first two arguments are read.
    for (const bool multiplayer : {false, true}) {
        auto extra = run_scripted(root, "extra_arguments", R"LUA(
function main()
    Two = GameRandom(500, 750)
    Free_Two = GameRandom.Free_Random(500, 750)
    Done = true
end
)LUA", multiplayer);
        auto more = run_scripted(root, "extra_arguments", R"LUA(
function main()
    Two = GameRandom(500, 750, 9000, "x")
    Free_Two = GameRandom.Free_Random(500, 750, 9000)
    Done = true
end
)LUA", multiplayer);
        expect(flag_global(more, "Done") && count_code(more.first, auth::codes::script_error) == 0
                && count_code(more.first, auth::codes::invalid_request) == 0
                && integer_global(more, "Two") == integer_global(extra, "Two")
                && integer_global(more, "Free_Two") == integer_global(extra, "Free_Two"),
            "RGC-195 GameRandom and Free_Random with more than two arguments use the first two");
    }
}

// RGC-190, #4434: a list lives in the script's state, so it is saved, restored, and equal on every worker count.
void distribution_state(const std::filesystem::path& root) {
    const std::string body = R"LUA(
function main()
    List = DiscreteDistribution.Create()
    List.Insert("a", 1)
    List.Insert("b", 2)
    List.Insert("c", 4)
    Taken = ""
    Free = GameRandom.Free_Random(1, 30000)
end
function Story_Event_Trigger(name)
    for i = 1, 30 do Taken = Taken .. List.Sample() end
    Free = GameRandom.Free_Random(1, 30000)
end
)LUA";
    const auto step = [&](Scripted& run, const eawr::sim::PartitionExecutor& executor, std::uint64_t tick, std::uint64_t& sequence) {
        const std::vector<st::ScriptCall> calls{{0, "Pick"}};
        take(cpn::forward_galactic_story_calls(run.scripts, *run.content, run.subs, calls, sequence));
        auth::ServiceOptions options; options.time_tick = tick;
        take(run.scripts.service(executor, options));
    };
    const auto taken = [&](Scripted& run) {
        const auto value = take(run.scripts.read_global(run.instance, "Taken"));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string("<none>");
    };
    auto original = run_scripted(root, "state", body);
    std::uint64_t sequence = 0;
    const auto saved = take(original.scripts.save());
    auto restored = run_scripted(root, "state_restored", body);
    take(restored.scripts.load(saved));
    expect(take(restored.scripts.state_hash()) == take(original.scripts.state_hash()), "a list and its closures restore into the saved state");
    std::uint64_t restored_sequence = 0;
    const eawr::sim::InlineExecutor inline_executor;
    step(original, inline_executor, 2, sequence);
    step(restored, inline_executor, 2, restored_sequence);
    expect(taken(original).size() == 30 && taken(original) == taken(restored), "a restored list samples the same entries the original does");
    expect(take(restored.scripts.state_hash()) == take(original.scripts.state_hash()), "the restored scheduler keeps the original's state, free stream included");
    const auto after_save = take(original.scripts.save());
    auto again = run_scripted(root, "state_again", body);
    take(again.scripts.load(after_save));
    expect(take(again.scripts.state_hash()) == take(original.scripts.state_hash()), "the state after the draws restores too");

    std::string reference_hash, reference_taken;
    for (const std::size_t workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        auto run = run_scripted(root, "state_workers", body, false, 4242, threaded);
        std::uint64_t counter = 0;
        step(run, threaded, 2, counter);
        const auto hash = take(run.scripts.state_hash());
        if (reference_hash.empty()) { reference_hash = hash; reference_taken = taken(run); }
        expect(hash == reference_hash && taken(run) == reference_taken, "the sampled entries and the state are equal on " + std::to_string(workers) + " workers");
    }
}

// WST-90..94: full faction lookup, registered-player order, local alias and per-script wrapper identity.
// #7101/#7102: Get_Game_Mode answers the galactic mode's name in the story host (L-51), and Player.Is_Human answers whether the registered
// player's seat is human-controlled. The mods call both from their first story pass (StoryUtil.GetPlayerAgnosticPlot, FTGULibrary, GCUtility*).
void game_mode_and_human(const std::filesystem::path& root) {
    cpn::GalacticStoryPlayers roster;
    roster.factions = {"Copper", "Indigo"};
    roster.players = {{9, "Copper", "Normal", true}, {7, "Indigo", "Normal", false}};
    roster.players[0].name = "Human display";
    roster.players[1].name = "AI display";
    const std::string body = R"LUA(
function main()
    Mode = Get_Game_Mode()
    CopperName = Find_Player("Copper").Get_Name()
    IndigoName = Find_Player("Indigo").Get_Name()
    local tr_manager = {human_player = Find_Player("Copper")}
    local fotr_manager = {human_player = Find_Player("Copper")}
    TR_ResourceName = tr_manager.human_player.Get_Name()
    FotR_ResourceName = fotr_manager.human_player.Get_Name()
    CopperHuman = Find_Player("Copper").Is_Human()
    IndigoHuman = Find_Player("Indigo").Is_Human()
    IndigoKind = type(Find_Player("Indigo").Is_Human())
    Alike = Find_Player("copper").Is_Human() == CopperHuman
end
)LUA";
    // S4 class: a bad Get_Name argument is a nonfatal warning and no value, never a script error; the thread runs on.
    {
        const eawr::sim::InlineExecutor inline_executor;
        auto bad = run_scripted(root, "name_bad_argument", R"LUA(
function main()
    Extra = Find_Player("Copper").Get_Name(1)
    ExtraIsNil = Extra == nil
    After = Find_Player("Copper").Get_Name()
    Done = true
end
)LUA", false, 4242, inline_executor, roster);
        const auto after = take(bad.scripts.read_global(bad.instance, "After"));
        expect(flag_global(bad, "Done") && flag_global(bad, "ExtraIsNil") && count_code(bad.first, auth::codes::script_warning) == 1
            && count_code(bad.first, auth::codes::script_error) == 0 && after && std::get_if<std::string>(&after->data)
            && *std::get_if<std::string>(&after->data) == "Human display",
            "Get_Name with an extra argument warns once, answers nil and the thread goes on (never a script error)");
    }
    std::string reference;
    for (const std::size_t workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        auto run = run_scripted(root, "human_mode", body, false, 4242, threaded, roster);
        expect(run.first.diagnostics.empty(), "Get_Game_Mode and Is_Human raise no diagnostic");
        const auto human_name = take(run.scripts.read_global(run.instance, "CopperName"));
        const auto ai_name = take(run.scripts.read_global(run.instance, "IndigoName"));
        expect(human_name && std::get_if<std::string>(&human_name->data) && *std::get_if<std::string>(&human_name->data) == "Human display"
            && ai_name && std::get_if<std::string>(&ai_name->data) && *std::get_if<std::string>(&ai_name->data) == "AI display",
            "Get_Name returns the stored human and AI display names, independently of faction (RGC-126)");
        for (const char* global : {"TR_ResourceName", "FotR_ResourceName"}) {
            const auto value = take(run.scripts.read_global(run.instance, global));
            const auto* name = value ? std::get_if<std::string>(&value->data) : nullptr;
            expect(name && *name == "Human display", std::string(global) + " reads the player stored in a resource manager (#6917)");
        }
        const auto mode = take(run.scripts.read_global(run.instance, "Mode"));
        const auto kind = take(run.scripts.read_global(run.instance, "IndigoKind"));
        expect(mode && std::get_if<std::string>(&mode->data) && *std::get_if<std::string>(&mode->data) == "Galactic",
            "Get_Game_Mode answers Galactic in the galactic story host");
        expect(flag_global(run, "CopperHuman") && !flag_global(run, "IndigoHuman") && flag_global(run, "Alike")
            && kind && std::get_if<std::string>(&kind->data) && *std::get_if<std::string>(&kind->data) == "boolean",
            "Is_Human is true for the human seat's player and a boolean false for an AI seat's, whichever way the faction is spelled");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "the mode and human answers are equal on " + std::to_string(workers) + " workers");
    }
}

void player_lookup(const std::filesystem::path& root) {
    // Synthetic names, including a loaded faction with no player; deliberately unsorted player IDs.
    const cpn::GalacticStoryPlayers roster{{"Copper", "Indigo", "Unseated", "Minor"},
        {{9, "Copper"}, {7, "Indigo"}, {2, "Copper"}, {11, "Minor"}}, 7, {}};
    const eawr::sim::InlineExecutor inline_executor;
    const auto run = [&](const std::string& name, const std::string& body, const cpn::GalacticStoryPlayers& players) {
        return run_scripted(root, name, "function Count_Values(...) return arg.n end\n" + body, false, 4242, inline_executor, players);
    };
    const std::string body = R"LUA(
function main()
    First = Find_Player("cOpPeR")
    Again = Find_Player("COPPER")
    Local = Find_Player("LoCaL")
    LocalValues = Count_Values(Find_Player("local"))
    Minor = Find_Player("minor")
    Same = rawequal(First, Again)
    NoPlayer = Find_Player("Unseated") == nil
    NoValues = Count_Values(Find_Player("Unseated"))
    Before = GameRandom()
    for i = 1, 32 do Find_Player("Copper") end
    After = GameRandom()
end
function Story_Event_Trigger(name)
    Same = Same and rawequal(First, Find_Player("Copper")) and rawequal(Local, Find_Player("local"))
end
)LUA";
    auto found = run("players", body, roster);
    expect(found.first.diagnostics.empty(), "known faction and local lookups succeed without diagnostics");
    const auto handle_id = [&](Scripted& value, std::string_view name) {
        const auto result = take(value.scripts.read_global(value.instance, name));
        const auto* handle = result ? std::get_if<auth::Handle>(&result->data) : nullptr;
        return handle ? handle->id : ~std::uint64_t{};
    };
    expect(handle_id(found, "First") == 2, "case-insensitive lookup chooses the first matching player-table ID");
    expect(handle_id(found, "Local") == 7, "local follows the configured observer, independently of script owner 1");
    expect(handle_id(found, "Minor") == 11, "a non-major loaded faction is available");
    expect(flag_global(found, "Same"), "repeated lookups reuse the wrapper identity within the script");
    auto multiplayer = run_scripted(root, "players_multiplayer", "function Count_Values(...) return arg.n end\n" + body,
        true, 4242, inline_executor, roster);
    expect(multiplayer.first.diagnostics.empty() && integer_global(multiplayer, "LocalValues") == 0 && handle_id(multiplayer, "First") == 2,
        "multiplayer deliberately has no per-peer local identity, even if the caller supplies a local player");
    expect(flag_global(found, "NoPlayer") && integer_global(found, "NoValues") == 0,
        "a known faction without a registered player returns no values, without an error");
    auto control = run("player_draw_control", "function main() Before = GameRandom() After = GameRandom() end", roster);
    expect(number_global(found, "Before") == number_global(control, "Before") && number_global(found, "After") == number_global(control, "After"),
        "player lookup consumes no random draws");
    auto without_local = roster;
    without_local.local_player.reset();
    auto no_local = run("no_local", "function main() Missing = Count_Values(Find_Player('local')) end", without_local);
    expect(no_local.first.diagnostics.empty() && integer_global(no_local, "Missing") == 0, "headless local has no fallback to a human or script owner");
    auto multiplayer_absent = run_scripted(root, "players_multiplayer_absent", "function Count_Values(...) return arg.n end\n" + body,
        true, 4242, inline_executor, without_local);
    expect(multiplayer_absent.first.diagnostics.empty() && integer_global(multiplayer_absent, "LocalValues") == 0,
        "multiplayer's absent canonical local player returns no values without diagnostics");
    // Co-op deviation: a shared local player is exposed in multiplayer, and only that one; the per-peer one stays hidden.
    auto shared = roster;
    shared.shared_local_player = shared.local_player;
    shared.local_player = 99;
    auto shared_run = run_scripted(root, "players_shared_local", "function Count_Values(...) return arg.n end\n" + body,
        true, 4242, inline_executor, shared);
    expect(shared_run.first.diagnostics.empty() && integer_global(shared_run, "LocalValues") == 1 && handle_id(shared_run, "Local") == 7,
        "co-op: multiplayer Find_Player('local') returns the shared faction, never the per-peer local player");
    auto shared_unregistered = roster;
    shared_unregistered.shared_local_player = 98;
    auto shared_missing = run_scripted(root, "players_shared_unregistered", "function Count_Values(...) return arg.n end\n" + body,
        true, 4242, inline_executor, shared_unregistered);
    expect(shared_missing.first.diagnostics.empty() && integer_global(shared_missing, "LocalValues") == 0,
        "an unregistered shared local player returns no values");
    without_local.local_player = 99;
    auto invalid_local = run("invalid_local", "function main() Missing = Count_Values(Find_Player('LOCAL')) end", without_local);
    expect(invalid_local.first.diagnostics.empty() && integer_global(invalid_local, "Missing") == 0, "an absent configured local player returns no wrapper");

    const std::vector<std::string> invalid{
        "return Find_Player()", "return Find_Player('Copper', 'Indigo')", "return Find_Player('Copper', nil)",
        "return Find_Player(1)", "return Find_Player(nil)", "return Find_Player(false)", "return Find_Player(function() end)",
        "local t = {} t.self = t return Find_Player(t)", "return Find_Player('Unknown')", "return Find_Player(' Copper')", "return Find_Player('')"};
    for (std::size_t i = 0; i < invalid.size(); ++i) {
        auto failed = run("invalid_player_" + std::to_string(i),
            "function main() local ok, n = pcall(function() return Count_Values((function() " + invalid[i] +
            " end)()) end) if not ok or n ~= 0 then error('Expected zero return values') end end", roster);
        bool named = false;
        for (const auto& diagnostic : failed.first.diagnostics)
            named |= diagnostic.message.find("Find_Player") != std::string::npos;
        expect(named && failed.scripts.instances().empty() && count_code(failed.first, auth::codes::invalid_request) == 1 &&
            count_code(failed.first, auth::codes::script_error) == 0,
            "invalid player lookup returns no values and requests script exit even through pcall, case " + std::to_string(i));
    }

    const auto saved = take(found.scripts.save());
    std::string reference;
    for (const std::size_t workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto restored = run("players_restore", body, roster);
        take(restored.scripts.load(saved));
        const auto before = take(restored.scripts.state_hash());
        expect(before == take(found.scripts.state_hash()), "saved player wrappers restore with their script graph");
        std::uint64_t sequence = 0;
        const std::vector<st::ScriptCall> calls{{0, "Again"}};
        take(cpn::forward_galactic_story_calls(restored.scripts, *restored.content, restored.subs, calls, sequence));
        auth::ServiceOptions options; options.time_tick = 2;
        const auto report = take(restored.scripts.service(executor, options));
        expect(report.diagnostics.empty() && flag_global(restored, "Same"), "restored wrappers compare equal to fresh lookups");
        const auto hash = take(restored.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "player lookup continuation is equal on " + std::to_string(workers) + " workers");
    }
}
void live_object_and_difficulty(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    std::shared_ptr<const gc::GalacticSnapshot> published;
    const auto publish = [&](std::vector<gc::CensusObject> actors) {
        gc::NativeSnapshotChanges changes;
        changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::move(actors));
        published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    };
    gc::CensusObject older{}; older.id = 40; older.original_type = 70; older.current_type = 70;
    gc::CensusObject newer = older; newer.id = 41;
    gc::CensusObject dead = older; dead.id = 38; dead.dead = true;
    gc::CensusObject pending = older; pending.id = 39; pending.delete_pending = true;
    publish({newer, dead, pending, older});
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "HARD"}, {2, "Indigo", "Normal"}};
    players.types = {{"Hero_Probe", 70}};
    players.planets = {{"Planet_Probe", base->planets().front().id}};
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        publish({newer, dead, pending, older});
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "live_" + std::to_string(workers), R"LUA(
function main()
    First = Find_First_Object("hero_probe")
    Same = rawequal(First, Find_First_Object("HERO_PROBE", "ignored"))
    Missing = Find_First_Object("Absent") == nil
    Planet = Find_First_Object("planet_probe")
    Player = Find_Player("Copper")
    Difficulty = Player.Get_Difficulty()
    HumanDifficulty = Find_Player("Indigo").Get_Difficulty()
    coroutine.yield(true)
    Next = Find_First_Object("Hero_Probe")
    DifficultyAfter = Player.Get_Difficulty()
end
)LUA", false, 4242, executor, players, [&] { return published; });
        const auto object_id = [&](auth::ScriptScheduler& scripts, std::string_view name) {
            const auto value = take(scripts.read_global(run.instance, name));
            const auto* object = value ? std::get_if<auth::Handle>(&value->data) : nullptr;
            return object ? object->id : 0;
        };
        expect(run.first.diagnostics.empty() && object_id(run.scripts, "First") == 41,
            "first-object chooses the newest live matching object independent of publication order (RGC-113)");
        expect(flag_global(run, "Same") && flag_global(run, "Missing")
            && object_id(run.scripts, "Planet") == base->planets().front().id,
            "first-object interns wrappers, returns nil for missing types, and resolves planet names");
        const auto difficulty = take(run.scripts.read_global(run.instance, "Difficulty"));
        const auto human = take(run.scripts.read_global(run.instance, "HumanDifficulty"));
        expect(difficulty && std::get<std::string>(difficulty->data) == "Hard"
            && human && std::get<std::string>(human->data) == "Normal", "player methods expose configured difficulty and the non-AI default");
        const auto saved = take(run.scripts.save());
        auto restored = take(cpn::create_galactic_story_scheduler(*run.content, story_config(4242), false, players, [&] { return published; }));
        take(restored.load(saved));
        newer.id = 42;
        publish({newer});
        auth::ServiceOptions options; options.time_tick = 2;
        const auto next = take(run.scripts.service(executor, options));
        const auto loaded = take(restored.service(executor, options));
        const auto after = take(restored.read_global(run.instance, "DifficultyAfter"));
        expect(next.diagnostics.empty() && loaded.diagnostics.empty() && object_id(run.scripts, "Next") == 42
            && object_id(restored, "Next") == 42 && after && std::get<std::string>(after->data) == "Hard",
            "lookup follows births/removals and restored player handles retain difficulty");
        expect(take(restored.state_hash()) == take(run.scripts.state_hash()), "restored live lookup continuation matches");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "live object lookup and player difficulty agree across worker counts");
        newer.id = 41;
    }
}
// #8613: the weighted list and an object's Service_Wrapper answer in a story script as they do in an object script (GOL-18, L-32).
void story_weighted_lists_and_service(const std::filesystem::path& root) {
    cpn::GalacticStoryPlayers players{};
    players.planets = {{"Planet_1", 9}};
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "weighted_" + std::to_string(workers), R"LUA(
function main()
    local list = WeightedTypeList.Create()
    local other = WeightedTypeList.Create()
    list.Parse({"fighter", "Bomber"}, {3, 2, 9})
    Kept = table.getn(list.Names) == 2 and list.Names[1] == "FIGHTER" and list.Names[2] == "BOMBER" and list.Weights[2] == 2
    Apart = table.getn(other.Names) == 0
    list.Parse({"a", "b"}, {5})
    Short = table.getn(list.Names) == 1 and list.Weights[1] == 5
    FindPlanet("Planet_1").Service_Wrapper()
    Serviced = true
end
)LUA", false, 4242, executor, players);
        expect(flag_global(run, "Kept") && flag_global(run, "Apart") && flag_global(run, "Short"),
            "a story script's weighted lists keep upper-case names and weights per list (GOL-18)");
        expect(flag_global(run, "Serviced"), "Service_Wrapper on an object without in-range registrations does nothing and the script goes on");
        expect(run.first.diagnostics.size() == 1 && run.first.diagnostics.front().code == std::string(auth::codes::script_warning)
            && run.first.diagnostics.front().message.find("types and weights are mismatched") != std::string::npos,
            "the only report is the warning for the name without a weight");
    }
    // The mounted library is pinned whole, so the list's Lua module joins the saved module set only where a running script
    // reaches a use of it: else every older save of a campaign with story scripts would be refused.
    const auto admitted = [&](const std::string& name, const std::string& story) {
        const auto data = root / ("weighted_" + name) / "loose";
        std::filesystem::remove_all(root / ("weighted_" + name));
        write(data / "scripts" / "library" / "lists.lua", "function Make_List() return WeightedTypeList.Create() end\n");
        write(data / "scripts" / "library" / "sub" / "step.lua", "require(\"Lists\")\n");
        write(data / "scripts" / "story" / "Rand_Script.lua", story);
        eawr::vfs::MountSpec mount; mount.layer_id = "weighted-" + name; mount.data_root = data;
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        const auto subs = std::vector<st::SubPlotDef>{sub("R.xml", "Rand_Script", {})};
        const auto content = take(cpn::GalacticStoryScripts::load(files, subs));
        return take(cpn::create_galactic_story_scheduler(*content, story_config(1), false, players)).has_module("EAWR/Object/WeightedTypeList.lua");
    };
    expect(admitted("reached", "require(\"sub/Step\")\nfunction main() end\n"), "a use reached through two requires admits the list module");
    expect(!admitted("unreached", "-- WeightedTypeList\nfunction main() end\n"),
        "a library module no story script requires leaves the saved module set as it was");
}

// GOL-11 for the story scripts (Halo GC, EAWR-SCRIPT-0215): Find_All_Objects_Of_Type is bound in the story host once the setup
// hands it the object query vocabulary. It filters the completed world's live actors by player, category/property mask or original
// type (name or handle) like the object scripts' query, answers newest first (RGC-113, kept across a save and load), and stays
// unbound (named fault) without it.
void story_find_all_objects(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    const auto actor = [](std::uint64_t id, gc::TypeId type, gc::PlayerId owner) {
        gc::CensusObject row{}; row.id = id; row.original_type = row.current_type = type; row.owner = owner; return row;
    };
    auto dead = actor(35, 70, 1); dead.dead = true;
    auto pending = actor(36, 70, 1); pending.delete_pending = true;
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector<gc::CensusObject>{
        actor(44, 71, 1), actor(40, 70, 1), actor(42, 70, 2), dead, pending, actor(41, 72, 2)});
    const std::shared_ptr<const gc::GalacticSnapshot> published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper"}, {2, "Indigo"}};
    players.types = {{"Hero_Probe", 70}, {"Gain_Structure", 71}, {"Plain_Ship", 72}};
    auto catalog = std::make_shared<cpn::GalacticObjectQueryCatalog>();
    catalog->categories = {{"STRUCTURE", 1}, {"FRIGATE", 2}, {"YEARLYMORALEGAIN", 4}};
    catalog->properties = {{"ISRUSHTARGET", 1}};
    catalog->types = {{70, {70, "Hero_Probe", 2, 0, true}}, {71, {71, "Gain_Structure", 1 | 4, 0, true}}, {72, {72, "Plain_Ship", 2, 0, true}}};
    for (const auto& [id, type] : catalog->types) {
        std::string upper = type.name;
        for (char& c : upper) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
        catalog->names.emplace(std::move(upper), id);
    }
    players.object_query_catalog = catalog;
    // The script reduces each answer to the owners of its objects in answer order ("C" Copper, "I" Indigo), so the test reads
    // plain strings; the order is checked against Find_First_Object (the newest live object of a type).
    const auto owners = [](Scripted& run, std::string_view name) {
        const auto value = take(run.scripts.read_global(run.instance, name));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string("<missing>");
    };
    const eawr::sim::InlineExecutor executor;
    auto run = run_scripted(root, "find_all", R"LUA(
function Owners(list)
    local copper = Find_Player("Copper")
    local out = ""
    for _, o in ipairs(list) do
        if rawequal(o.Get_Owner(), copper) then out = out .. "C" else out = out .. "I" end
    end
    return out
end
function SameList(a, b)
    if table.getn(a) ~= table.getn(b) then return false end
    for i = 1, table.getn(a) do if not rawequal(a[i], b[i]) then return false end end
    return true
end
function main()
    local copper = Find_Player("Copper")
    TypeValid = Find_Object_Type("Hero_Probe").Is_Valid()
    Compared = StringCompare("Rebel", "REBEL") and not StringCompare("Rebel")
    local by_type = Find_All_Objects_Of_Type("hero_probe")
    local mask = Find_All_Objects_Of_Type(Find_Player("Indigo"), "Structure | Frigate")
    ByType = Owners(by_type)
    ByHandle = Owners(Find_All_Objects_Of_Type(Find_Object_Type("Hero_Probe")))
    ByPlayer = Owners(Find_All_Objects_Of_Type(copper))
    Gain = Owners(Find_All_Objects_Of_Type(copper, "YearlyMoraleGain"))
    Mask = Owners(mask)
    Both = Owners(Find_All_Objects_Of_Type(copper, "Hero_Probe"))
    NoMatch = Owners(Find_All_Objects_Of_Type(copper, "IsRushTarget"))
    FirstIsNewest = rawequal(by_type[1], Find_First_Object("Hero_Probe")) and rawequal(mask[2], Find_First_Object("Plain_Ship"))
    SameObject = rawequal(mask[1], by_type[1])
    local planets = FindPlanet.Get_All_Planets()
    coroutine.yield(true)
    local again = Find_All_Objects_Of_Type("hero_probe")
    LoadedSame = SameList(by_type, again) and SameList(planets, FindPlanet.Get_All_Planets())
    LoadedByType = Owners(again)
end
)LUA", false, 4242, executor, players, [&] { return published; });
    expect(flag_global(run, "TypeValid"), "an object type wrapper answers Is_Valid, so the stock SpawnList spawns it");
    expect(run.first.diagnostics.empty(), "Find_All_Objects_Of_Type runs in a story script without a fault");
    expect(flag_global(run, "Compared"), "StringCompare is bound in the story host and ignores case (L-58)");
    expect(owners(run, "ByType") == "IC" && owners(run, "ByHandle") == "IC",
        "by original type, by name or handle: the live actors (identities 40 and 42; the dead and removal-pending ones left out)");
    expect(flag_global(run, "FirstIsNewest") && flag_global(run, "SameObject"),
        "the answer is newest first (42 before 40 and 41) and its wrappers are the interned ones Find_First_Object returns");
    {
        auto restored = take(cpn::create_galactic_story_scheduler(*run.content, story_config(4242), false, players, [&] { return published; }));
        take(restored.load(take(run.scripts.save())));
        auth::ServiceOptions options; options.time_tick = 2;
        const auto next = take(restored.service(executor, options));
        const auto value = take(restored.read_global(run.instance, "LoadedByType"));
        const auto same = take(restored.read_global(run.instance, "LoadedSame"));
        expect(next.diagnostics.empty() && value && std::get<std::string>(value->data) == "IC" && same && std::get<bool>(same->data),
            "the object and planet lists keep their newest-first order across a save and load");
    }
    expect(owners(run, "ByPlayer") == "CC", "a player alone selects that player's live actors (40 and 44)");
    expect(owners(run, "Gain") == "C" && owners(run, "Mask") == "II",
        "a category flag (the mod's YearlyMoraleGain) and an or-mask select through the type's category bits");
    expect(owners(run, "Both") == "C" && owners(run, "NoMatch").empty(),
        "player and type combine; a property nothing carries answers an empty table");

    // RS-01, L-61: an unrecognized or missing filter is a script error that answers nil; the thread runs on past the first call
    // (both are reported in one pass) and the script then ends before the call after its yield.
    int bad_case = 0;
    for (const auto& [call, text] : {std::pair{"Find_All_Objects_Of_Type(\"No_Such_Name\")", "FindAllObjectsOfType -- unknown filter parameter 1."},
             std::pair{"Find_All_Objects_Of_Type(Find_Player(\"Copper\"), \"No_Such_Name\")", "FindAllObjectsOfType -- unknown filter parameter 2."},
             std::pair{"Find_All_Objects_Of_Type()", "FindAllObjectsOfType -- Expected a filter parameter."}}) {
        auto bad = run_scripted(root, "find_all_bad_" + std::to_string(bad_case++),
            script_error_pass("", "if " + std::string(call) + " ~= nil then error('expected nil') end"), false, 4242, executor, players,
            [&] { return published; });
        const auto named = std::count_if(bad.first.diagnostics.begin(), bad.first.diagnostics.end(), [&](const auto& diagnostic) {
            return diagnostic.code == auth::codes::invalid_request && diagnostic.message.find(text) != std::string::npos;
        });
        expect(named == 2 && ends_after_its_pass(bad), std::string(call) + ": a script error that answers nil and ends the script (L-61)");
    }

    // No vocabulary: the call keeps its named unbound fault, as before.
    cpn::GalacticStoryPlayers bare = players; bare.object_query_catalog.reset();
    auto unbound = run_scripted(root, "find_all_unbound", "function main() Find_All_Objects_Of_Type(\"Hero_Probe\") end\n", false, 4242, executor, bare,
        [&] { return published; });
    bool named = false;
    for (const auto& diagnostic : unbound.first.diagnostics) named = named || diagnostic.message.find("Find_All_Objects_Of_Type is unbound") != std::string::npos;
    expect(named, "without the object query vocabulary the story call still reports the unbound API");
}
// #7132: Player.Get_Credits / Get_Tech_Level read the published economy; Set_Tech_Level / Lock_Tech / Unlock_Tech stage one story-effect
// command each (the session applies it through the story reward provider, tested in story_player_effects_tests). A bad argument is a
// named fault of that script thread and stages nothing. A restored scheduler carries on from the same point on every worker count.
std::string effect_line(const auth::ScriptCommand& command) {
    std::string out;
    for (const auto& argument : command.arguments) {
        const auto* text = std::get_if<std::string>(&argument.data);
        out += (text ? *text : std::string("?")) + "|";
    }
    return out;
}
std::vector<std::string> effect_lines(const auth::ServiceReport& report) {
    std::vector<std::string> lines;
    for (const auto& command : report.commands)
        if (command.verb == cpn::verb_story_effect) lines.push_back(effect_line(command));
    return lines;
}
void player_economy_and_effects(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto setup = gc::synthetic_galaxy(shape);
    const auto whole = [](std::int64_t n) { return take(Fixed::from_integer(n)); };
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(700), whole(10000), 2, 5}, {2, whole(900), whole(10000), 4, 5}}};
    auto world = take(gc::GalacticSession::create(setup));
    const auto published = world.snapshot();
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.types = {{"Hero_Probe", 70}};
    const auto reader = [&] { return published; };
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "effects_" + std::to_string(workers), R"LUA(
function main()
    local player = Find_Player("Copper")
    Credits = player.Get_Credits()
    Tech = player.Get_Tech_Level()
    OtherCredits = Find_Player("Indigo").Get_Credits()
    OtherTech = Find_Player("Indigo").Get_Tech_Level()
    player.Set_Tech_Level(Tech + 1)
    player.Lock_Tech(Find_Object_Type("Hero_Probe"))
    player.Unlock_Tech(Find_Object_Type("Hero_Probe"))
    coroutine.yield(true)
    player.Set_Tech_Level(Tech + 3)
end
)LUA", false, 4242, executor, players, reader);
        expect(run.first.diagnostics.empty() && integer_global(run, "Credits") == 700 && integer_global(run, "Tech") == 2
            && integer_global(run, "OtherCredits") == 900 && integer_global(run, "OtherTech") == 4,
            "Get_Credits and Get_Tech_Level answer the published economy of each player, case " + std::to_string(workers));
        const auto first = effect_lines(run.first);
        expect(first == (std::vector<std::string>{"SET_TECH_LEVEL|1|Copper|3|", "LOCK_TECH|1|Hero_Probe||", "UNLOCK_TECH|1|Hero_Probe||"}),
            "the three effects stage the story reward of their name, in script order, for the calling player");
        const auto saved = take(run.scripts.save());
        auto restored = take(cpn::create_galactic_story_scheduler(*run.content, story_config(4242), false, players, reader));
        take(restored.load(saved));
        expect(take(restored.state_hash()) == take(run.scripts.state_hash()), "a restored scheduler matches after the effects were staged");
        auth::ServiceOptions options; options.time_tick = 2;
        const auto next = take(run.scripts.service(executor, options));
        const auto loaded = take(restored.service(executor, options));
        expect(effect_lines(next) == std::vector<std::string>{"SET_TECH_LEVEL|1|Copper|5|"} && effect_lines(loaded) == effect_lines(next),
            "the restored script continues with the one effect it had left, and the staged ones do not repeat");
        const auto hash = take(run.scripts.state_hash());
        expect(take(restored.state_hash()) == hash, "restored continuation matches");
        if (reference.empty()) reference = hash;
        expect(hash == reference, "effects and reads agree across worker counts");
    }

    // Faults: each is one thread's fault, named by the call; nothing is staged; the other threads run on.
    auto bad = run_scripted(root, "effects_faults", R"LUA(
function F1() Find_Player("Copper").Set_Tech_Level(-1) end
function F2() Find_Player("Copper").Set_Tech_Level(1.5) end
function F3() Find_Player("Copper").Set_Tech_Level("two") end
function F4() Find_Player("Copper").Set_Tech_Level() end
function main()
    for i = 1, 4 do Create_Thread("F" .. i) end
    coroutine.yield(true)
    Alive = true
end
)LUA", false, 4242, eawr::sim::InlineExecutor{}, players, reader);
    std::size_t named{};
    for (const auto& row : bad.first.diagnostics)
        if (row.message.find("Set_Tech_Level") != std::string::npos) ++named;
    expect(named >= 4 && effect_lines(bad.first).empty(), "each bad argument is a fault named by its call and stages nothing");
    auth::ServiceOptions options; options.time_tick = 2;
    static_cast<void>(take(bad.scripts.service(eawr::sim::InlineExecutor{}, options)));
    expect(flag_global(bad, "Alive"), "the main thread runs on after the faulty threads");

    // WST-126a: a bad Lock_Tech / Unlock_Tech is reported and sets the script's exit flag; the calling thread runs on to its yield.
    int bad_case = 0;
    for (const std::string call : {"Lock_Tech(nil)", "Unlock_Tech(5)", "Lock_Tech(Find_Player(\"Indigo\"))",
             "Unlock_Tech(Find_Object_Type(\"Absent_Type\"))", "Lock_Tech()"}) {
        auto exiting = run_scripted(root, "effects_exit_" + std::to_string(bad_case++),
            "function main()\n    local player = Find_Player(\"Copper\")\n    player." + call
                + "\n    player.Unlock_Tech(Find_Object_Type(\"Hero_Probe\"))\n    coroutine.yield(true)\n"
                  "    player.Lock_Tech(Find_Object_Type(\"Hero_Probe\"))\nend\n",
            false, 4242, eawr::sim::InlineExecutor{}, players, reader);
        expect(effect_lines(exiting.first) == std::vector<std::string>{"UNLOCK_TECH|1|Hero_Probe||"}
                && count_code(exiting.first, auth::codes::invalid_request) == 1 && count_code(exiting.first, auth::codes::script_error) == 0,
            "WST-126a " + call + " is one report and the following statements still run");
        auth::ServiceOptions later; later.time_tick = 2;
        expect(effect_lines(take(exiting.scripts.service(eawr::sim::InlineExecutor{}, later))).empty(),
            "WST-126a " + call + " ends the script after that thread");
    }

    // No economy published: the read is a named fault, not a made-up zero.
    auto none = run_scripted(root, "effects_no_economy", R"LUA(
function main() Credits = Find_Player("Copper").Get_Credits() end
)LUA", false, 4242, eawr::sim::InlineExecutor{}, players, {});
    std::size_t unavailable{};
    for (const auto& row : none.first.diagnostics) if (row.message.find("Get_Credits") != std::string::npos) ++unavailable;
    expect(unavailable == 1 && !number_global(none, "Credits"), "Get_Credits without a published economy is one named fault and no value");
}
// WST-125..127: Type.Is_Build_Locked / Is_Obsolete / Is_Affiliated_With answer the published production setup (the player's build lists and the
// type's authored initial lock and affiliation) and agree on every worker count.
// GA-23: the next star base a planet can build, as a type object.
void next_starbase_type(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    gc::ProductionSetup production;
    const auto planet = [&](std::size_t index, gc::PlayerId owner, gc::TypeId starbase, std::int64_t level, std::int64_t maximum) {
        gc::PlanetProduction row;
        row.planet = base->planets()[index].id;
        row.target_owner = owner;
        row.starbase_owner = starbase ? owner : 0;
        row.starbase_type = starbase;
        row.space_level = level;
        row.maximum_space_level = maximum;
        production.planets.push_back(std::move(row));
    };
    planet(0, 1, 0, 0, 3);   // no star base: the faction's first one
    planet(1, 2, 80, 1, 3);  // level 1: the next of its chain
    planet(2, 2, 80, 1, 1);  // at the planet's maximum
    planet(3, 2, 80, 1, 3);  // a star base is being built
    gc::ProductionEntry queued{};
    queued.type = 81;
    production.planets.back().queues[0].push_back(queued);
    gc::NativeSnapshotChanges changes;
    changes.production = production;
    const auto published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Rebel", "Empire"};
    players.players = {{1, "Rebel", "Normal"}, {2, "Empire", "Normal"}};
    players.types = {{"Rebel_Star_Base_1", 70}, {"Empire_Star_Base_1", 80}, {"Empire_Star_Base_2", 81}};
    players.starbases = {{70, {0, 1}}, {80, {81, 1}}, {81, {0, 2}}};
    players.first_starbases = {{"REBEL", 70}, {"EMPIRE", 80}};
    const char* names[] = {"First", "Upgrade", "Full", "Busy"};
    for (std::size_t index = 0; index < 4; ++index) players.planets.emplace_back(names[index], base->planets()[index].id);
    auto run = run_scripted(root, "next_base", R"LUA(
function main()
    local first = FindPlanet("First").Get_Next_Starbase_Type()
    local upgrade = FindPlanet("Upgrade").Get_Next_Starbase_Type()
    First = first.Get_Name() == "REBEL_STAR_BASE_1" -- RGC-30: type names read in upper case
    Upgrade = upgrade.Get_Name() == "EMPIRE_STAR_BASE_2"
    Full = FindPlanet("Full").Get_Next_Starbase_Type() == nil
    Busy = FindPlanet("Busy").Get_Next_Starbase_Type() == nil
end
)LUA", false, 4242, eawr::sim::InlineExecutor{}, players, [&] { return published; });
    expect(run.first.diagnostics.empty() && flag_global(run, "First") && flag_global(run, "Upgrade") && flag_global(run, "Full")
        && flag_global(run, "Busy"), "GA-23 Get_Next_Starbase_Type answers the next buildable star base or nothing");
}

void type_lock_and_affiliation_reads(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 3;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    gc::NativeSnapshotChanges changes;
    // Player 1 has unlocked the type, player 2 holds it on its locked list; only player 1 is affiliated with it.
    gc::ProductionSetup production;
    production.players.resize(2);
    production.players[0].player = 1; production.players[0].unlocked = {70};
    production.players[1].player = 2; production.players[1].locked = {70};
    production.technology_types.push_back({70, 0, true, false, {1}});
    changes.production = production;
    const auto published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.types = {{"Hero_Probe", 70}};
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "type_lock_" + std::to_string(workers), R"LUA(
function main()
    local hero = Find_Object_Type("Hero_Probe")
    local copper, indigo = Find_Player("Copper"), Find_Player("Indigo")
    LockedCopper = hero.Is_Build_Locked(copper)
    LockedIndigo = hero.Is_Build_Locked(indigo)
    ObsoleteCopper = hero.Is_Obsolete(copper)
    ObsoleteIndigo = hero.Is_Obsolete(indigo)
    AffiliatedCopper = hero.Is_Affiliated_With(copper)
    AffiliatedIndigo = hero.Is_Affiliated_With(indigo)
    BadArgument = not pcall(function() return hero.Is_Obsolete(hero) end)
    Done = true
end
)LUA", false, 4242, executor, players, [&] { return published; });
        expect(flag_global(run, "Done"), "the type lock reads run to the end, case " + std::to_string(workers));
        expect(!flag_global(run, "LockedCopper") && flag_global(run, "LockedIndigo") && !flag_global(run, "ObsoleteCopper")
            && flag_global(run, "ObsoleteIndigo") && flag_global(run, "AffiliatedCopper") && !flag_global(run, "AffiliatedIndigo")
            && flag_global(run, "BadArgument"),
            "Is_Build_Locked, Is_Obsolete and Is_Affiliated_With read the player's lists and the type's authored lock and affiliation (WST-125..127)");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "type lock reads agree across worker counts");
    }
}
void advisor_hints_switch(const std::filesystem::path& root) {
    cpn::GalacticStoryPlayers players{}; players.factions = {"Copper"}; players.players = {{1, "Copper", "Normal"}};
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "hints_" + std::to_string(workers), R"LUA(
function main()
    local player = Find_Player("Copper")
    player.Enable_Advisor_Hints("Space", false)
    player.Enable_Advisor_Hints("Land", false)
    player.Enable_Advisor_Hints("Galactic", true)
    player.Enable_Advisor_Hints("Nowhere", false)
    Continued = true
    coroutine.yield(true)
end
)LUA", true, 4242, executor, players);
        expect(flag_global(run, "Continued") && run.scripts.retired_instances().empty()
            && count_code(run.first, auth::codes::unsupported_api) == 1 && run.first.load_notes.empty(),
            "Enable_Advisor_Hints keeps the story script running; only a name that is no mode is reported");
        std::vector<std::pair<std::string, bool>> requests;
        for (const auto& command : run.first.presentation) {
            if (command.verb != cpn::verb_advisor_hints || command.arguments.size() != 3) continue;
            const auto* who = std::get_if<auth::Handle>(&command.arguments[0].data);
            const auto* mode = std::get_if<std::string>(&command.arguments[1].data);
            const auto* on = std::get_if<bool>(&command.arguments[2].data);
            if (who && who->id == 1 && mode && on) requests.emplace_back(*mode, *on);
        }
        expect(requests == std::vector<std::pair<std::string, bool>>{{"Space", false}, {"Land", false}, {"Galactic", true}} && run.first.commands.empty(),
            "WGUI-104 each mode's switch is published for the player's HUD, in call order, and is no world command");
        const auto hash = take(run.scripts.state_hash());
        if (workers == 1) reference = hash; else expect(hash == reference, "advisor hint switches are equal on 1/2/4/8");
    }
}

// WST-130: the two tutorial flags are accepted (the stock Underworld tutorial sets one in its first state) and reported as not
// held; a missing or non-boolean flag is a script error naming the call.
void tutorial_flags(const std::filesystem::path& root) {
    cpn::GalacticStoryPlayers players{}; players.factions = {"Copper"}; players.players = {{1, "Copper", "Normal"}};
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "tutorial_flags_" + std::to_string(workers), R"LUA(
function main()
    local player = Find_Player("Copper")
    player.Set_Black_Market_Tutorial(true)
    player.Set_Sabotage_Tutorial(false)
    Missing = not pcall(function() player.Set_Black_Market_Tutorial() end)
    NotBoolean = not pcall(function() player.Set_Sabotage_Tutorial("yes") end)
    Continued = true
    coroutine.yield(true)
end
)LUA", true, 4242, executor, players);
        expect(flag_global(run, "Continued") && run.scripts.retired_instances().empty()
            && count_code(run.first, auth::codes::unsupported_api) == 2 && run.first.load_notes.empty(),
            "WST-130: Set_Black_Market_Tutorial and Set_Sabotage_Tutorial are accepted and the story script goes on");
        expect(flag_global(run, "Missing") && flag_global(run, "NotBoolean"),
            "WST-130: a missing or non-boolean tutorial flag is a script error");
        const auto hash = take(run.scripts.state_hash());
        if (workers == 1) reference = hash; else expect(hash == reference, "tutorial flag calls are equal on 1/2/4/8");
    }
}

void planet_lookup(const std::filesystem::path& root) {
    cpn::GalacticStoryPlayers input{};
    input.planets = {{"Azure", 9}, {"aZure", 7}, {"Amber", 2}};
    auto run = run_scripted(root, "planets", R"LUA(
function main()
    First = FindPlanet("aZuRe")
    Same = rawequal(First, FindPlanet("AZURE", "ignored"))
    Missing = FindPlanet("Absent") == nil
    Object = Find_First_Object("azure")
end
)LUA", false, 4242, eawr::sim::InlineExecutor{}, input);
    const auto result = take(run.scripts.read_global(run.instance, "First"));
    const auto* handle = result ? std::get_if<auth::Handle>(&result->data) : nullptr;
    expect(run.first.diagnostics.empty() && handle && handle->id == 9, "a repeated planet name resolves to the newest planet (RGC-113)");
    const auto first_object = take(run.scripts.read_global(run.instance, "Object"));
    const auto* object = first_object ? std::get_if<auth::Handle>(&first_object->data) : nullptr;
    expect(object && object->id == 9, "Find_First_Object of a repeated planet name answers the newest planet");
    expect(flag_global(run, "Same") && flag_global(run, "Missing"), "lookup ignores extra arguments, reuses wrappers, and returns nil for unknown names");
    auto invalid = run_scripted(root, "invalid_planet", "function main() FindPlanet(false) end",
        false, 4242, eawr::sim::InlineExecutor{}, input);
    expect(count_code(invalid.first, auth::codes::invalid_request) == 1 && invalid.scripts.instances().empty(),
        "non-string planet lookup diagnoses and ends the script");
}
// RGC-176..178: the three creation bindings against a recording stand-in for the ordered native shadow. The native
// creation itself (identities, journal, free-store hand-off) is covered by the installed-game story case.
struct SpawnLog {
    std::vector<std::string> actions;
    std::uint64_t next{500};
    std::uint64_t first_object{}; // what Find_First_Object's batch query answers
    bool null_creation{};
    bool ai_owner{true};
    bool missing_actor{};
    unsigned move_polls{};     // polls a story movement block answers unfinished before it finishes
    bool move_no_path{};       // Move_To answers a block finished at set-up with the no-path warning
    bool invade_warning{};     // Invade answers the warning text
};
struct SpawnState final : auth::ImmediateEffectState {
    std::shared_ptr<SpawnLog> log;
    explicit SpawnState(std::shared_ptr<SpawnLog> shared) : log(std::move(shared)) {}
    std::unique_ptr<auth::ImmediateEffectState> clone() const override { return std::make_unique<SpawnState>(log); }
    eawr::core::Result<auth::ValueList> apply(std::string_view action, const auth::ValueList& args) override {
        std::string row(action);
        for (const auto& value : args) {
            if (const auto* handle = std::get_if<auth::Handle>(&value.data)) row += ":" + std::to_string(handle->kind) + "/" + std::to_string(handle->id);
            if (const auto* table = std::get_if<std::vector<auth::Value>>(&value.data)) {
                row += ":[";
                for (const auto& item : *table)
                    if (const auto* handle = std::get_if<auth::Handle>(&item.data)) row += std::to_string(handle->kind) + "/" + std::to_string(handle->id) + ",";
                row += "]";
            }
        }
        log->actions.push_back(row);
        if (action == "galactic.spawn_unit") {
            if (log->null_creation) return eawr::core::Result<auth::ValueList>::success({});
            return eawr::core::Result<auth::ValueList>::success({auth::Value{std::vector<auth::Value>{auth::Value{auth::Handle{1, log->next++}}}}});
        }
        if (action == "galactic.story_move") {
            const auto fleet = std::get<auth::Handle>(args.at(0).data).id;
            if (log->move_no_path)
                return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{cpn::handle_story_movement, fleet, 0}},
                    auth::Value::text("no_path"), auth::Value{auth::Handle{1, 9}}, auth::Value{auth::Handle{1, 9}}});
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{cpn::handle_story_movement, fleet, 9}}});
        }
        if (action == "galactic.story_move_poll") {
            if (log->move_polls) { --log->move_polls; return eawr::core::Result<auth::ValueList>::success({auth::Value{false}}); }
            return eawr::core::Result<auth::ValueList>::success({auth::Value{true}});
        }
        if (action == "galactic.story_invade") {
            if (log->invade_warning) return eawr::core::Result<auth::ValueList>::success({auth::Value::text("Invade -- this fleet is not at a planet.")});
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{1, 9}},
                auth::Value{std::vector<auth::Value>{auth::Value{auth::Handle{1, 21}}, auth::Value{auth::Handle{1, 31}}}}});
        }
        if (action == "galactic.story_prevent_ai_usage") {
            if (log->missing_actor) return eawr::core::Result<auth::ValueList>::success({auth::Value{false}, auth::Value{std::string("actor")}});
            if (!log->ai_owner) return eawr::core::Result<auth::ValueList>::success({auth::Value{false}, auth::Value{std::string("pool")}});
            return eawr::core::Result<auth::ValueList>::success({auth::Value{true}});
        }
        return eawr::core::Result<auth::ValueList>::success({});
    }
    eawr::core::Result<auth::ValueList> query(std::string_view name, const auth::ValueList& args) const override {
        if (name == "galactic.story_object_removed") {
            const auto row = "galactic.object_despawn:1/" + std::to_string(std::get<auth::Handle>(args.at(0).data).id);
            return eawr::core::Result<auth::ValueList>::success(
                {auth::Value{std::find(log->actions.begin(), log->actions.end(), row) != log->actions.end()}});
        }
        if (name == "galactic.first_object_of_type" && log->first_object)
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{1, log->first_object}}});
        if (name == "galactic.story_object_valid")
            return eawr::core::Result<auth::ValueList>::success({auth::Value{std::get<auth::Handle>(args.at(0).data).id >= 500}});
        // GOL-09: the batch's facts of a unit this step created: owner 1, planet 9, container 800, current and original type 70.
        if (name == "galactic.story_object_facts") {
            if (std::get<auth::Handle>(args.at(0).data).id != 500) return eawr::core::Result<auth::ValueList>::success({});
            auth::ValueList facts;
            for (const std::uint64_t number : {1U, 9U, 800U, 70U, 70U}) facts.push_back(auth::Value{auth::Handle{1, number}});
            return eawr::core::Result<auth::ValueList>::success(std::move(facts));
        }
        if (name == "galactic.story_move_fleet")
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{1, std::get<auth::Handle>(args.at(0).data).id}}});
        if (name == "galactic.story_object_planet")
            return std::get<auth::Handle>(args.at(0).data).id < 500 ? eawr::core::Result<auth::ValueList>::success({})
                : eawr::core::Result<auth::ValueList>::success({auth::Value{true}, auth::Value{auth::Handle{1, 9}}});
        if (name == "galactic.object_find_all")
            return eawr::core::Result<auth::ValueList>::success({auth::Value{std::vector<auth::Value>{auth::Value{auth::Handle{1, 42}}}}});
        if (name == "galactic.object_valid") return eawr::core::Result<auth::ValueList>::success({auth::Value{true}});
        if (name == "galactic.object_planet") return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{1, 9}}});
        if (name == "galactic.object_type") return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{3, 70}}});
        if (name == "galactic.object_owner") return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{2, 1}}});
        return eawr::core::Result<auth::ValueList>::success({});
    }
};
struct SpawnHost final : auth::ImmediateEffectHost {
    std::shared_ptr<SpawnLog> log;
    std::function<void()> published; // what a world publication sets off inside the service
    explicit SpawnHost(std::shared_ptr<SpawnLog> shared) : log(std::move(shared)) {}
    eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>> capture() const override {
        return eawr::core::Result<std::unique_ptr<auth::ImmediateEffectState>>::success(std::make_unique<SpawnState>(log));
    }
    eawr::core::Result<void> publish(std::unique_ptr<auth::ImmediateEffectState>) override {
        if (published) published();
        return eawr::core::Result<void>::success();
    }
};

// #8793: a publication can set off a scoring call while its service is still running (a script's Activate_Ability answered at
// once by an AI seat). The call is keyed to that very tick; a save taken at the barrier must load, and the call runs once.
void event_submitted_during_publication_survives_save() {
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    take(modules.add("Late.lua", "Ran = 0\nfunction Late() Ran = Ran + 1 end\n"
        "function main() Spawn_Unit(Find_Object_Type('Hero_Probe'), Planet(), Player()) end\nCreate_Thread('main')\n"));
    cpn::GalacticStoryPlayers players{}; players.types = {{"Hero_Probe", 70}};
    auto log = std::make_shared<SpawnLog>();
    const auto make = [&](const std::shared_ptr<SpawnHost>& host) {
        auto scripts = take(auth::ScriptScheduler::create(config, modules));
        take(cpn::register_galactic_object_bindings(scripts, players, std::make_shared<cpn::GalacticStoryLink>()));
        take(scripts.register_binding("Planet", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{1, 9}}});
        }));
        take(scripts.register_binding("Player", [](auth::BindingContext&, const auth::ValueList&) {
            return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{2, 1}}});
        }));
        take(scripts.set_immediate_effect_host(host, 1));
        return scripts;
    };
    auto host = std::make_shared<SpawnHost>(log);
    auto scripts = make(host);
    take(scripts.create_instance(41, "Late.lua"));
    bool submitted{};
    host->published = [&] {
        if (std::exchange(submitted, true)) return;
        auth::ScriptEvent event;
        event.key = {scripts.completed_tick() + 1, auth::galactic_story_call_producer, 41, 1};
        event.target = 41; event.kind = auth::ScriptEvent::Kind::call; event.name = "Late";
        take(scripts.submit_event(std::move(event)));
    };
    auth::ServiceOptions options; options.time_tick = 1;
    static_cast<void>(take(scripts.service(eawr::sim::InlineExecutor{}, options)));
    expect(submitted, "the publication ran inside the service");
    const auto saved = take(scripts.save());
    auto restored = make(std::make_shared<SpawnHost>(log));
    const auto loaded = restored.load(saved);
    expect(loaded.has_value(), "a save with a call submitted during publication loads");
    if (!loaded) return;
    for (std::uint64_t frame = 2; frame <= 3; ++frame) {
        options.time_tick = frame;
        static_cast<void>(take(restored.service(eawr::sim::InlineExecutor{}, options)));
    }
    const auto ran = take(restored.read_global(41, "Ran"));
    expect(ran && std::get<eawr::script::numeric::LuaNumber>(ran->data) == eawr::script::numeric::LuaNumber(1),
        "and the call runs exactly once");
}

// #13008, ML-31: an object script's require searches Library, GameObject, FreeStore, Miscellaneous and Story, in that order.
void object_module_search(const std::filesystem::path& root) {
    std::filesystem::remove_all(root);
    const auto scripts = root / "loose" / "scripts";
    // shared_<n> stands in folder n and every later one; each copy answers its own folder's number.
    const std::vector<std::string> folders{"library", "gameobject", "freestore", "miscellaneous", "story"};
    for (std::size_t folder = 0; folder < folders.size(); ++folder)
        for (std::size_t first = 0; first <= folder; ++first)
            write(scripts / folders[folder] / ("shared_" + std::to_string(first + 1) + ".lua"),
                "return " + std::to_string(folder + 1) + "\n");
    write(scripts / "story" / "unit_table.lua", "Unit_Table = { Bonus = 7 }\n");
    write(scripts / "ai" / "elsewhere.lua", "return 9\n");
    write(scripts / "gameobject" / "upgrade.lua", R"LUA(
require('unit_table')
Order = 0
for index = 1, 5 do Order = Order * 10 + require('shared_' .. index) end
Count = 0
function Base_Definitions() ServiceRate = 0 end
function main()
    while true do Count = Count + Unit_Table.Bonus; coroutine.yield(true) end
end
)LUA");
    write(scripts / "gameobject" / "missing.lua", "require('no_such_module')\nfunction main() end\n");
    write(scripts / "gameobject" / "outside.lua", "require('elsewhere')\nfunction main() end\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-search"; mount.data_root = root / "loose";
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "Upgrade"}, {8, "Missing"}, {9, "Outside"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    const auto actor = [](std::uint64_t id, eawr::sim::galactic::TypeId type) {
        eawr::sim::galactic::CensusObject made{}; made.id = id; made.original_type = made.current_type = type; return made;
    };
    const std::vector actors{actor(41, 8), actor(42, 7), actor(43, 9)};
    constexpr auto running = cpn::GalacticObjectScripts::instance_base + 42;
    using Number = eawr::script::numeric::LuaNumber;
    const auto number = [&](auth::ScriptScheduler& scheduler, std::string_view name) {
        const auto value = take(scheduler.read_global(running, name));
        const auto* found = value ? std::get_if<Number>(&value->data) : nullptr;
        return found ? *found : Number(-1);
    };
    std::optional<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auth::SessionConfig config; config.galactic_clock = true;
        auto live = take(content->create_scheduler(config));
        const auto faults = take(content->reconcile(live, actors, executor));
        const auto names = [&](std::uint64_t id, std::string_view module) {
            return std::count_if(faults.begin(), faults.end(), [&](const auto& row) {
                return row.instance == cpn::GalacticObjectScripts::instance_base + id && row.message.find(module) != std::string::npos;
            }) == 1;
        };
        expect(faults.size() == 2 && names(41, "no_such_module") && names(43, "elsewhere"),
            "#13008 a module in none of the five folders is an error of the script that requires it");
        const auto instances = live.instances();
        expect(instances.size() == 1 && instances.front() == running, "#13008 the script with a Story module runs beside the failed ones");
        if (instances.size() != 1) return;
        for (std::uint64_t frame = 1; frame <= 3; ++frame)
            expect(take(content->service(live, frame, executor)).diagnostics.empty(), "#13008 the running script reports nothing");
        expect(number(live, "Order") == Number(12345), "#13008 a module in several folders comes from the first in search order");
        const auto before = number(live, "Count");
        expect(before > Number(0), "#13008 the object thread uses the Story module's table");
        const auto saved = take(live.save());
        auto restored = take(content->create_scheduler(config));
        take(restored.load(saved));
        expect(take(content->reconcile(restored, actors, executor)).empty(), "#13008 a restore keeps the attachments");
        for (std::uint64_t frame = 4; frame <= 6; ++frame) {
            expect(take(content->service(live, frame, executor)).diagnostics.empty()
                && take(content->service(restored, frame, executor)).diagnostics.empty(), "#13008 both continue without a report");
            expect(take(live.state_hash()) == take(restored.state_hash()), "#13008 the restored script continues identically");
        }
        expect(number(restored, "Count") > before, "#13008 the restored thread still runs with the Story module's table");
        const auto hash = take(live.state_hash());
        if (!reference) reference = hash;
        expect(hash == *reference, "#13008 every worker count gives the same state");
    }
}

void object_global_values(const std::filesystem::path& root) {
    const auto data = root / "object_globals" / "loose";
    std::filesystem::remove_all(root / "object_globals");
    write(data / "scripts" / "gameobject" / "globals.lua", R"LUA(
function Base_Definitions() ServiceRate = 0 end
function main()
    Seen = GlobalValue.Get('story_probe') == 17
    GlobalValue.Set('object_probe', 42)
    Done = GlobalValue.Get('object_probe') == 42
    coroutine.yield(true)
end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-globals"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "Globals"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = take(content->create_scheduler(config));
    take(cpn::register_galactic_object_bindings(scripts, {}, {}, [](const std::string& key) -> std::optional<auth::Value> {
        if (key == "story_probe") return auth::Value::number(eawr::script::numeric::LuaNumber(17));
        return std::nullopt;
    }));
    eawr::sim::galactic::CensusObject object{}; object.id = 40; object.original_type = object.current_type = 7;
    const eawr::sim::InlineExecutor executor;
    take(content->reconcile(scripts, std::vector{object}, executor));
    auto first = take(content->service(scripts, 1, executor));
    auto second = take(content->service(scripts, 2, executor));
    const auto instances = scripts.instances();
    if (std::find(instances.begin(), instances.end(), (std::uint64_t{1} << 40) + 40) == instances.end()) {
        std::string faults;
        for (const auto& diagnostic : first.diagnostics) faults += " [" + diagnostic.message + "]";
        for (const auto& diagnostic : second.diagnostics) faults += " [" + diagnostic.message + "]";
        expect(false, "object GlobalValue script retired:" + faults);
        return;
    }
    const auto done = take(scripts.read_global((std::uint64_t{1} << 40) + 40, "Done"));
    const auto seen = take(scripts.read_global((std::uint64_t{1} << 40) + 40, "Seen"));
    expect(first.diagnostics.empty() && second.diagnostics.empty() && done && std::get_if<bool>(&done->data)
        && *std::get_if<bool>(&done->data), "object scripts can write and read their staged GlobalValue");
    expect(seen && std::get_if<bool>(&seen->data) && *std::get_if<bool>(&seen->data),
        "object scripts can read the campaign registry");
}

// WST-126a in the object-script host: the report, the exit flag, and the rest of the call still runs.
void object_bad_tech_type() {
    auth::SessionConfig config; config.galactic_clock = true;
    cpn::GalacticStoryPlayers players;
    players.players = {{1, "Copper", "Normal"}};
    players.types = {{"Hero_Probe", 70}};
    for (const std::string method : {"Lock_Tech", "Unlock_Tech"}) {
        auth::ModuleManifest modules;
        take(modules.add("Tech.lua", "function main()\n    Player()." + method + "(nil)\n    Player()." + method
            + "(Kind())\nend\nCreate_Thread('main')\n"));
        auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
        take(cpn::register_galactic_object_bindings(scripts, players));
        for (const auto& [name, kind, id] : {std::tuple{"Player", eawr::script::foc::handle_player, 1},
                 std::tuple{"Kind", eawr::script::foc::handle_type, 70}})
            take(scripts.register_binding(name, [kind = kind, id = id](auth::BindingContext&, const auth::ValueList&) {
                return eawr::core::Result<auth::ValueList>::success(
                    {auth::Value{auth::Handle{kind, static_cast<std::uint64_t>(id)}}});
            }));
        take(scripts.create_instance(7, "Tech.lua"));
        auth::ServiceOptions options; options.time_tick = 1;
        const auto report = take(scripts.service(eawr::sim::InlineExecutor{}, options));
        expect(effect_lines(report).size() == 1 && count_code(report, auth::codes::invalid_request) == 1
                && count_code(report, auth::codes::script_error) == 0,
            "WST-126a object scripts: " + method + "(nil) is reported and the next statement still runs");
    }
}

void object_registration_order(const std::filesystem::path& root) {
    const auto data = root / "registration" / "loose";
    std::filesystem::remove_all(root / "registration");
    write(data / "scripts" / "gameobject" / "order.lua", R"LUA(
function Base_Definitions() ServiceRate = 0 end
function main() Object.Despawn(); coroutine.yield(true) end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-registration"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "Order"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = take(content->create_scheduler(config));
    take(cpn::register_galactic_object_bindings(scripts, {}));
    auto log = std::make_shared<SpawnLog>();
    take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(log), 4));
    eawr::sim::galactic::CensusObject first{}; first.id = 40; first.original_type = first.current_type = 7;
    auto second = first; second.id = 99;
    const eawr::sim::InlineExecutor executor;
    take(content->reconcile(scripts, std::vector{first}, executor));
    take(content->reconcile(scripts, std::vector{first, second}, executor));
    take(content->service(scripts, 1, executor));
    const auto saved = take(scripts.save());
    auto restored = take(content->create_scheduler(config));
    take(cpn::register_galactic_object_bindings(restored, {}));
    auto restored_log = std::make_shared<SpawnLog>();
    take(restored.set_immediate_effect_host(std::make_shared<SpawnHost>(restored_log), 4));
    take(restored.load(saved));
    take(content->service(scripts, 2, executor));
    take(content->service(restored, 2, executor));
    expect(log->actions.size() == 2 && log->actions[0].ends_with("/99") && log->actions[1].ends_with("/40")
        && restored_log->actions == log->actions && take(restored.state_hash()) == take(scripts.state_hash()),
        "object scripts run in reverse registration order before and after restore");
}

// GOL-20 on the object-script host: the same sinks, so an object script that ends itself with the stock library's ScriptError
// sequence gets text back from DumpCallStack and its message is reported once as a diagnostic.
void object_script_error_message(const std::filesystem::path& root) {
    const auto data = root / "object_error" / "loose";
    std::filesystem::remove_all(root / "object_error");
    write(data / "scripts" / "gameobject" / "failing.lua", R"LUA(
function Base_Definitions() ServiceRate = 0 end
function main()
    _ScriptMessage("Object script check failed")
    local stack = DumpCallStack()
    Joined = stack .. "\n"
    _ScriptMessage(stack)
    Again = DumpCallStack()
    Done = true
    coroutine.yield(true)
end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-error"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "Failing"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = take(content->create_scheduler(config));
    take(cpn::register_galactic_object_bindings(scripts, {}));
    eawr::sim::galactic::CensusObject object{}; object.id = 40; object.original_type = object.current_type = 7;
    const eawr::sim::InlineExecutor executor;
    take(content->reconcile(scripts, std::vector{object}, executor));
    // main first runs on an object's first admitted turn, which may be the second service (GOL-05/06): take both reports.
    auto report = take(content->service(scripts, 1, executor));
    const auto later = take(content->service(scripts, 2, executor));
    report.diagnostics.insert(report.diagnostics.end(), later.diagnostics.begin(), later.diagnostics.end());
    int named = 0;
    for (const auto& diagnostic : report.diagnostics)
        if (diagnostic.code == std::string(auth::codes::script_error) && diagnostic.message == "ScriptError: Object script check failed") ++named;
    const auto done = take(scripts.read_global((std::uint64_t{1} << 40) + 40, "Done"));
    std::string seen;
    for (const auto& diagnostic : report.diagnostics) seen += " [" + diagnostic.code + ": " + diagnostic.message + "]";
    expect(done && std::get_if<bool>(&done->data) && *std::get_if<bool>(&done->data),
        "the object script ran to its end (diagnostics:" + seen + ")");
    expect(named == 1 && report.diagnostics.size() == 1,
        "an object script gets text from DumpCallStack and its ScriptError message is reported once (diagnostics:" + seen + ")");
}

// #10278: Attach_Particle_Effect takes a type name (or a type) and an optional bone; a bad call is reported and the script goes on.
void object_particle_attach(const std::filesystem::path& root) {
    const auto data = root / "particle_attach" / "loose";
    std::filesystem::remove_all(root / "particle_attach");
    write(data / "scripts" / "gameobject" / "marker.lua", R"LUA(
function Base_Definitions() ServiceRate = 0 end
function main()
    Object.Attach_Particle_Effect("Display_Marker_1")
    Object.Attach_Particle_Effect("DISPLAY_MARKER_1", "Root")
    Object.Attach_Particle_Effect("Display_Marker_9")
    Object.Attach_Particle_Effect()
    Done = true
    coroutine.yield(true)
end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-particle-attach"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "Marker"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = take(content->create_scheduler(config));
    cpn::GalacticStoryPlayers players{};
    players.unplaced_types = {{"DISPLAY_MARKER_1", 71}};
    take(cpn::register_galactic_object_bindings(scripts, players));
    eawr::sim::galactic::CensusObject object{}; object.id = 40; object.original_type = object.current_type = 7;
    const eawr::sim::InlineExecutor executor;
    take(content->reconcile(scripts, std::vector{object}, executor));
    auto report = take(content->service(scripts, 1, executor));
    const auto later = take(content->service(scripts, 2, executor));
    report.diagnostics.insert(report.diagnostics.end(), later.diagnostics.begin(), later.diagnostics.end());
    std::string seen;
    int drawn = 0, refused = 0;
    for (const auto& diagnostic : report.diagnostics) {
        seen += " [" + diagnostic.code + ": " + diagnostic.message + "]";
        if (diagnostic.code == std::string(auth::codes::unsupported_api)) ++drawn;
        if (diagnostic.code == std::string(auth::codes::script_error)) ++refused;
    }
    const auto done = take(scripts.read_global((std::uint64_t{1} << 40) + 40, "Done"));
    expect(done && std::get_if<bool>(&done->data) && *std::get_if<bool>(&done->data),
        "the object script runs past Attach_Particle_Effect (diagnostics:" + seen + ")");
    expect(drawn >= 1 && refused >= 1 && seen.find("unknown game object type Display_Marker_9") != std::string::npos,
        "a known type is accepted; an unknown type and a missing parameter are reported (diagnostics:" + seen + ")");
}

void unplaced_type_identities() {
    using TypeId = eawr::sim::galactic::TypeId;
    using Row = std::pair<std::string, TypeId>;
    cpn::GalacticStoryPlayers players{};
    players.types = {{"Placed_A", 5}, {"Placed_B", 6}};
    const std::vector<std::string> names{"Placed_A", "zeta_structure", "Alpha_Structure", "placed_b", "Alpha_Structure"};
    // A plan binding handed out identity 12 although no selection row carries it: the floor keeps the new identities above it.
    expect(cpn::assign_unplaced_object_types(names, 12, players, {}) == 0, "every name gets an identity");
    expect(players.unplaced_types == std::vector<Row>{{"ALPHA_STRUCTURE", 13}, {"ZETA_STRUCTURE", 14}},
        "unplaced identities start above every source's floor, in sorted name order, without the placed names");
    cpn::GalacticStoryPlayers peer{};
    peer.types = players.types;
    expect(cpn::assign_unplaced_object_types(std::vector<std::string>{"zeta_structure", "alpha_structure", "Placed_A"}, 12, peer, {}) == 0
        && peer.unplaced_types == players.unplaced_types, "the same name set gives every peer the same identities");
    cpn::GalacticStoryPlayers other{};
    other.types = players.types;
    expect(cpn::assign_unplaced_object_types(std::vector<std::string>{"alpha_structure", "beta_structure"}, 12, other, {}) == 0
        && other.unplaced_types != players.unplaced_types, "a different unplaced name set gives a different table (hashed into the setup digest)");
    // #8225: a plan binding without a selection row is named by the plan's own identity, not by a second one.
    const std::vector<cpn::FleetTypeBinding> bindings{{5, "Placed_A"}, {6, "Placed_B"}, {12, "Zeta_Structure"}};
    cpn::GalacticStoryPlayers planned{};
    planned.types = players.types;
    const auto floor = take(cpn::object_type_identity_floor(bindings, 2));
    expect(floor == 14, "the floor is the highest plan binding and one identity per planet location");
    expect(cpn::assign_unplaced_object_types(names, floor, planned, bindings) == 0
        && planned.unplaced_types == std::vector<Row>{{"ALPHA_STRUCTURE", 15}, {"ZETA_STRUCTURE", 12}},
        "a bound name without a selection row keeps its binding's identity");
    // #8225: names that get no identity are counted, never dropped silently.
    constexpr auto last = std::numeric_limits<TypeId>::max();
    cpn::GalacticStoryPlayers full{};
    full.planets = {{"Planet_A", 1}, {"Planet_B", 2}};
    expect(cpn::assign_unplaced_object_types(std::vector<std::string>{"alpha", "beta", "gamma"}, last - 1, full, {}) == 2
        && full.unplaced_types == std::vector<Row>{{"ALPHA", last}}, "names past the last identity are counted");
    expect(cpn::assign_planet_object_types(last - 1, full) == 2 && full.planet_types.empty(), "planet types past the last identity are counted");
    const std::vector<cpn::FleetTypeBinding> highest{{last - 1, "Last"}};
    expect(cpn::object_type_identity_floor(highest, 1).has_value() && !cpn::object_type_identity_floor(highest, 2),
        "planet identities that do not fit are refused");
}

// #8225: the object-script host takes the session's mode, not a guess from the shared co-op player: a multiplayer session without
// one has no local player (WST-91/92) and Free_Random draws from the synchronised stream with a warning (RGC-196).
void object_session_mode(const std::filesystem::path& root) {
    const auto data = root / "object-mode" / "loose";
    std::filesystem::remove_all(root / "object-mode");
    write(data / "scripts" / "gameobject" / "modeprobe.lua", R"LUA(
function Base_Definitions()
    Has_Local = Find_Player("local") ~= nil
    GameRandom.Free_Random(500, 750)
end
function main() coroutine.yield(true) end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-mode"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "ModeProbe"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    struct Case { const char* label; bool multiplayer, shared, local, warned; };
    for (const auto& row : {Case{"single player", false, false, true, false}, Case{"multiplayer", true, false, false, true},
             Case{"co-op with one shared faction", true, true, true, true}}) {
        auth::SessionConfig config; config.galactic_clock = true;
        auto scripts = take(content->create_scheduler(config));
        cpn::GalacticStoryPlayers players{};
        players.factions = {"Empire", "Rebel"};
        players.players = {{3, "Empire"}, {5, "Rebel"}};
        players.local_player = 5; players.multiplayer = row.multiplayer;
        if (row.shared) players.shared_local_player = 3;
        take(cpn::register_galactic_object_bindings(scripts, players));
        take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(std::make_shared<SpawnLog>()), 4));
        eawr::sim::galactic::CensusObject actor{}; actor.id = 40; actor.original_type = actor.current_type = 7;
        const eawr::sim::InlineExecutor executor;
        take(content->reconcile(scripts, std::vector{actor}, executor));
        const auto report = take(content->service(scripts, 1, executor));
        const auto local = take(scripts.read_global((std::uint64_t{1} << 40) + 40, "Has_Local"));
        expect(local && std::get_if<bool>(&local->data) && *std::get_if<bool>(&local->data) == row.local,
            std::string("Find_Player('local') in ") + row.label);
        expect(count_code(report, auth::codes::script_warning) == (row.warned ? 1U : 0U)
            && report.diagnostics.size() == (row.warned ? 1U : 0U), std::string("Free_Random in ") + row.label);
    }
}

void unplaced_type_reach(const std::filesystem::path& root) {
    // GA-14: a type nothing places answers its authored reach, the nearest real value along the variant chain.
    const auto data = root / "unplaced-reach" / "Data";
    std::filesystem::remove_all(root / "unplaced-reach");
    write(data / "XML" / "GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
    write(data / "XML" / "objects.xml", "<Objects>"
        "<SpaceUnit Name=\"Placed_Hull\"><Targeting_Max_Attack_Distance>100</Targeting_Max_Attack_Distance></SpaceUnit>"
        "<SpaceUnit Name=\"Reach_Base\"><Targeting_Max_Attack_Distance>1500</Targeting_Max_Attack_Distance>"
        "<Targeting_Min_Attack_Distance>40</Targeting_Min_Attack_Distance></SpaceUnit>"
        "<SpaceUnit Name=\"Reach_Variant\"><Variant_Of_Existing_Type>Reach_Base</Variant_Of_Existing_Type>"
        "<Targeting_Max_Attack_Distance>900</Targeting_Max_Attack_Distance><Targeting_Min_Attack_Distance></Targeting_Min_Attack_Distance></SpaceUnit>"
        "<SpaceUnit Name=\"Reach_None\"/></Objects>");
    eawr::vfs::MountSpec mount; mount.layer_id = "unplaced-reach"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const auto loaded = take(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    cpn::GalacticStoryPlayers players{};
    players.types = {{"Placed_Hull", 5}};
    expect(cpn::assign_unplaced_object_types(loaded.catalog, 5, players, {}) == 0, "every catalog type gets an identity");
    using Number = eawr::script::numeric::LuaNumber;
    const auto reach = [&](const std::string_view name) -> std::optional<std::pair<Number, Number>> {
        for (const auto& [type, id] : players.unplaced_types) {
            if (type != name) continue;
            const auto found = players.type_reach.find(id);
            if (found == players.type_reach.end()) return std::nullopt;
            return std::pair{found->second.max, found->second.min};
        }
        return std::nullopt;
    };
    expect(reach("REACH_BASE") == std::pair{Number(1500), Number(40)}, "an unplaced type answers its authored reach (GA-14)");
    expect(reach("REACH_VARIANT") == std::pair{Number(900), Number(40)},
        "an unplaced variant answers its own value and inherits the one it leaves blank (GA-14)");
    expect(!reach("REACH_NONE") && !players.type_reach.contains(5),
        "a type that authors no reach gets no entry, and a placed type is left to the AI's type facts (GA-14)");
}

void object_start_time_bindings(const std::filesystem::path& root) {
    const auto data = root / "start-bindings" / "loose";
    std::filesystem::remove_all(root / "start-bindings");
    write(data / "scripts" / "gameobject" / "startprobe.lua", R"LUA(
function Base_Definitions()
    Types = WeightedTypeList.Create()
    Types.Parse({"fighter", "Bomber"}, {3, 2})
    Other = WeightedTypeList.Create()
    Empire = Find_Player("empire")
    Mixed = Find_Player("EMPIRE")
    Local = Find_Player("local")
    First_Planet = Find_First_Object("coruscant")
    First_Type = Find_First_Object("hero_probe")
    Nothing = Find_First_Object("nowhere")
    Unplaced = Find_Object_Type("Structure_X")
    Unplaced_Valid = Unplaced.Is_Valid()
    Unplaced_Name = Unplaced.Get_Name()
    Unknown_Type = Find_Object_Type("not_a_type")
    Count = table.getn(Types.Names)
    First_Name = Types.Names[1]
    Second_Name = Types.Names[2]
    First_Weight = Types.Weights[1]
    Second_Weight = Types.Weights[2]
    Other_Count = table.getn(Other.Names)
    Surplus = WeightedTypeList.Create()
    Surplus_Ok = pcall(Surplus.Parse, {"a", "b", "c"}, {1, 2, 3, 4})
    Surplus_Count = table.getn(Surplus.Names)
    Short = WeightedTypeList.Create()
    Short_Ok = pcall(Short.Parse, {"a", "b", "c", "d"}, {5, 6, 7})
    Short_Count = table.getn(Short.Names)
    Short_Weight = Short.Weights[2]
    Compared = StringCompare("Rebel", "REBEL") and not StringCompare("Rebel")
end
function main() Done = 1; coroutine.yield(true) end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "object-start-bindings"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "StartProbe"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    auth::SessionConfig config; config.galactic_clock = true;
    auto scripts = take(content->create_scheduler(config));
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Empire", "Rebel"};
    players.players = {{3, "Empire"}, {5, "Rebel"}};
    players.local_player = 5;
    players.planets = {{"Coruscant", 9}};
    players.types = {{"Hero_Probe", 70}};
    players.unplaced_types = {{"STRUCTURE_X", 71}};
    take(cpn::register_galactic_object_bindings(scripts, players));
    auto log = std::make_shared<SpawnLog>();
    take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(log), 4));
    eawr::sim::galactic::CensusObject actor{}; actor.id = 40; actor.original_type = actor.current_type = 7;
    const eawr::sim::InlineExecutor executor;
    take(content->reconcile(scripts, std::vector{actor}, executor));
    const auto report = take(content->service(scripts, 1, executor));
    // The one diagnostic is the Short list's mismatch warning below (GOL-18): logged once, nonfatal, nothing else.
    expect(report.diagnostics.size() == 1 && report.diagnostics.front().code == std::string(auth::codes::script_warning)
        && report.diagnostics.front().message.find("types and weights are mismatched") != std::string::npos,
        "start-time object bindings run Base_Definitions with only the one weight-mismatch warning");
    const auto instance = (std::uint64_t{1} << 40) + 40;
    const auto handle_id = [&](const char* name, std::uint32_t kind) -> std::optional<std::uint64_t> {
        const auto value = take(scripts.read_global(instance, name));
        if (!value) return std::nullopt;
        const auto* handle = std::get_if<auth::Handle>(&value->data);
        if (!handle || handle->kind != kind) return std::nullopt;
        return handle->id;
    };
    using Num = eawr::script::numeric::LuaNumber;
    const auto number = [&](const char* name) -> std::optional<Num> {
        const auto value = take(scripts.read_global(instance, name));
        if (!value) return std::nullopt;
        const auto* n = std::get_if<Num>(&value->data);
        return n ? std::optional<Num>(*n) : std::nullopt;
    };
    expect(handle_id("Empire", 2u) == 3 && handle_id("Mixed", 2u) == 3,
        "Find_Player resolves a faction name regardless of case");
    expect(handle_id("Local", 2u) == 5, "Find_Player('local') is the reference human");
    expect(handle_id("First_Planet", 1u) == 9,
        "Find_First_Object of a planet name returns that planet");
    expect(handle_id("First_Type", 1u) == 42, "Find_First_Object finds a live object of the named type");
    expect(!handle_id("Nothing", 1u), "Find_First_Object of an unknown name is nil");
    expect(handle_id("Unplaced", 3u) == 71 && !handle_id("Unknown_Type", 3u),
        "Find_Object_Type resolves a defined type nothing has placed yet and still answers nil for an unknown name");
    {
        const auto valid = take(scripts.read_global(instance, "Unplaced_Valid"));
        expect(valid && std::get<bool>(valid->data), "an unplaced type is a valid type wrapper");
        const eawr::units::UnitTables tables{};
        const std::vector<std::pair<std::string, eawr::sim::galactic::TypeId>> placed{{"Hero_Probe", 70}};
        const auto catalog = take(cpn::make_galactic_object_query_catalog(tables, placed, players.unplaced_types));
        const auto filter = cpn::parse_galactic_object_filter({auth::Value{auth::Handle{3u, 71}}}, catalog);
        const auto named = cpn::parse_galactic_object_filter({auth::Value::text("structure_x")}, catalog);
        expect(filter.has_value() && named.has_value(), "Find_All_Objects_Of_Type accepts an unplaced type by handle and by name");
    }
    expect(number("Count") == Num(2) && number("First_Weight") == Num(3) && number("Second_Weight") == Num(2) && number("Other_Count") == Num(0),
        "WeightedTypeList.Parse retains the weights per list");
    const auto first_name = take(scripts.read_global(instance, "First_Name"));
    const auto second_name = take(scripts.read_global(instance, "Second_Name"));
    expect(first_name && std::get<std::string>(first_name->data) == "FIGHTER" && second_name
        && std::get<std::string>(second_name->data) == "BOMBER", "WeightedTypeList.Parse retains upper-case names in order");
    // GOL-18: the names drive the pass. Surplus weights are ignored; a name with no weight logs one warning, keeps the pairs
    // before it and the call returns normally (the script is not stopped).
    const auto truth = [&](const char* name) -> std::optional<bool> {
        const auto value = take(scripts.read_global(instance, name));
        const auto* flag = value ? std::get_if<bool>(&value->data) : nullptr;
        return flag ? std::optional<bool>(*flag) : std::nullopt;
    };
    expect(truth("Compared") == true, "StringCompare is bound in the object host and ignores case (L-58)");
    expect(truth("Surplus_Ok") == true && number("Surplus_Count") == Num(3),
        "WeightedTypeList.Parse ignores weights beyond the last name without an error");
    expect(truth("Short_Ok") == true && number("Short_Count") == Num(3) && number("Short_Weight") == Num(6),
        "WeightedTypeList.Parse keeps the pairs before a name without a weight and the call does not fail");
}

void object_binding_primitives() {
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    take(modules.add("Object.lua", R"LUA(
-- The data's own base library defines TestValid in Lua; a native binding of that name would refuse this load.
function TestValid(wrapper)
    if wrapper == nil then return false end
    if wrapper.Is_Valid == nil then return false end
    return wrapper.Is_Valid()
end
function main()
    local t = Find_Object_Type('hero_probe')
    TypeValid = t.Is_Valid()
    GlobalTypeValid = TestValid(t)
    NilValid = TestValid(nil)
    Name = t.Get_Name()
    Mode = Get_Game_Mode()
    Count = 0
    for _, object in pairs(Find_All_Objects_Of_Type(t)) do
        if TestValid(object) and object.Get_Planet_Location() == Planet()
            and object.Get_Type() == t and object.Get_Game_Scoring_Type() == t and object.Get_Owner() == Player() then Count = Count + 1 end
    end
    local result = Spawn_Unit(t, Planet(), Player())
    result[1].Prevent_AI_Usage(true)
    result[1].Despawn()
    Story_Event('Probe', Planet())
    Flag = Check_Story_Flag(Player(), 'missing')
    Campaign = Is_Campaign_Game()
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    cpn::GalacticStoryPlayers players{}; players.types = {{"Hero_Probe", 70}};
    take(cpn::register_galactic_object_bindings(scripts, players, std::make_shared<cpn::GalacticStoryLink>()));
    take(scripts.register_binding("Planet", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{1, 9}}});
    }));
    take(scripts.register_binding("Player", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{2, 1}}});
    }));
    auto log = std::make_shared<SpawnLog>();
    take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(log), 1));
    take(scripts.create_instance(41, "Object.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(eawr::sim::InlineExecutor{}, options));
    if (!report.diagnostics.empty()) expect(false, report.diagnostics.front().message);
    const auto campaign = take(scripts.read_global(41, "Campaign"));
    expect(campaign && std::get<bool>(campaign->data), "Is_Campaign_Game returns true for galactic object scripts");
    expect(log->actions.size() == 3
        && log->actions[0].starts_with("galactic.spawn_unit")
        && log->actions[1].starts_with("galactic.story_prevent_ai_usage")
        && log->actions[2].starts_with("galactic.object_despawn"),
        "object bindings route placement, AI usage and despawn to the native owner");
    expect(report.commands.size() == 1 && report.commands.front().verb == "galactic.story_event",
        "object story events enter the world story command stream");
    const auto mode = take(scripts.read_global(41, "Mode"));
    const auto name = take(scripts.read_global(41, "Name"));
    const auto count = take(scripts.read_global(41, "Count"));
    const auto flag = take(scripts.read_global(41, "Flag"));
    const auto type_valid = take(scripts.read_global(41, "TypeValid"));
    const auto global_type_valid = take(scripts.read_global(41, "GlobalTypeValid"));
    const auto nil_valid = take(scripts.read_global(41, "NilValid"));
    expect(mode && name && std::get<std::string>(mode->data) == "Galactic"
        && std::get<std::string>(name->data) == "Hero_Probe", "object bindings preserve mode and authored type names");
    expect(count && std::get<eawr::script::numeric::LuaNumber>(count->data) == eawr::script::numeric::LuaNumber(1),
        "object enumeration and location reads reach the native owner");
    expect(flag && !std::get<bool>(flag->data), "object scripts read story flags from the world story link");
    expect(type_valid && std::get<bool>(type_valid->data), "loaded type wrappers satisfy TestValid");
    expect(global_type_valid && std::get<bool>(global_type_valid->data) && nil_valid && !std::get<bool>(nil_valid->data),
        "TestValid checks types and nil using the object host");
}

void object_perception_unavailable() {
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    take(modules.add("Unavailable.lua", "function main() EvaluatePerception('x', nil) end\nCreate_Thread('main')\n"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    take(cpn::register_galactic_object_bindings(scripts, {}));
    take(scripts.create_instance(41, "Unavailable.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(eawr::sim::InlineExecutor{}, options));
    expect(!report.load_notes.empty() && report.load_notes.front().message.find("EvaluatePerception is not available") != std::string::npos
        && !report.removed_instances.empty(), "unavailable world perception faults and retires the object script");
}

void object_sale_bindings() {
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    take(modules.add("Sale.lua", R"LUA(
function main()
    local cost = Find_Object_Type('Hero_Probe').Get_Build_Cost()
    Level = Find_Object_Type('Hero_Probe').Get_Tech_Level()
    Refund = cost / 3 + 1
    Player().Give_Money(Refund)
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    cpn::GalacticStoryPlayers players{}; players.types = {{"Hero_Probe", 70}};
    players.type_build_costs.emplace(70, take(eawr::sim::math::Fixed::from_integer(900)));
    players.type_tech_levels.emplace(70, 3);
    take(cpn::register_galactic_object_bindings(scripts, players, std::make_shared<cpn::GalacticStoryLink>()));
    take(scripts.register_binding("Player", [](auth::BindingContext&, const auth::ValueList&) {
        return eawr::core::Result<auth::ValueList>::success({auth::Value{auth::Handle{2, 1}}});
    }));
    auto log = std::make_shared<SpawnLog>();
    take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(log), 1));
    take(scripts.create_instance(41, "Sale.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(eawr::sim::InlineExecutor{}, options));
    const auto refund = take(scripts.read_global(41, "Refund"));
    const auto level = take(scripts.read_global(41, "Level"));
    expect(level && std::get<eawr::script::numeric::LuaNumber>(level->data) == eawr::script::numeric::LuaNumber(3),
        "Type.Get_Tech_Level answers the type's Tech_Level in an object script (GA-20)");
    expect(report.diagnostics.empty() && refund
        && std::get<eawr::script::numeric::LuaNumber>(refund->data) == eawr::script::numeric::LuaNumber(301)
        && log->actions.size() == 1 && log->actions.front().starts_with("galactic.give_money"),
        "object scripts compute the authored sale refund and send it to the world credit owner");
}

// GA-14: an object script reads the type's targeting reach before it checks the mode (several mods' ability scripts do), so the galactic
// object host answers it like the story host.
void object_type_reach_bindings() {
    auth::SessionConfig config; config.galactic_clock = true;
    auth::ModuleManifest modules;
    take(modules.add("Reach.lua", R"LUA(
function main()
    Far = Find_Object_Type('Hero_Probe').Get_Max_Range()
    Near = Find_Object_Type('Hero_Probe').Get_Min_Range()
    Done = true
end
Create_Thread('main')
)LUA"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(modules)));
    cpn::GalacticStoryPlayers players{}; players.types = {{"Hero_Probe", 70}};
    players.type_reach.emplace(70, cpn::GalacticStoryPlayers::TypeReach{eawr::script::numeric::LuaNumber(1250), eawr::script::numeric::LuaNumber(0)});
    take(cpn::register_galactic_object_bindings(scripts, players, std::make_shared<cpn::GalacticStoryLink>()));
    take(scripts.create_instance(41, "Reach.lua"));
    auth::ServiceOptions options; options.time_tick = 1;
    const auto report = take(scripts.service(eawr::sim::InlineExecutor{}, options));
    const auto far = take(scripts.read_global(41, "Far"));
    const auto near = take(scripts.read_global(41, "Near"));
    expect(report.diagnostics.empty() && far && near
        && std::get<eawr::script::numeric::LuaNumber>(far->data) == eawr::script::numeric::LuaNumber(1250)
        && std::get<eawr::script::numeric::LuaNumber>(near->data) == eawr::script::numeric::LuaNumber(0),
        "object scripts read a type's targeting reach (GA-14)");
}

void attached_object_calls_native(const std::filesystem::path& root) {
    std::filesystem::remove_all(root);
    const auto data = root / "loose";
    write(data / "scripts" / "library" / "helper.lua", R"LUA(
function CountAt(type_name, planet)
    local count = 0
    for _, object in pairs(Find_All_Objects_Of_Type(Find_Object_Type(type_name))) do
        if object.Is_Valid() and object.Get_Planet_Location() == planet then count = count + 1 end
    end
    return count
end
)LUA");
    write(data / "scripts" / "gameobject" / "beacon.lua", R"LUA(
require('helper')
function Base_Definitions() Object = nil; _ScriptMessage('start'); ServiceRate = 0 end
function main()
    local planet = Object.Get_Planet_Location()
    if CountAt('Hero_Probe', planet) == 1 then
        local created = Spawn_Unit(Find_Object_Type('Hero_Probe'), planet, Object.Get_Owner())
        created[1].Prevent_AI_Usage(true)
    end
    Object.Service_Wrapper()
    coroutine.yield(true)
end
)LUA");
    eawr::vfs::MountSpec mount; mount.layer_id = "attached-object"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<std::pair<eawr::sim::galactic::TypeId, std::string>> types{{7, "Beacon"}};
    const auto content = take(cpn::GalacticObjectScripts::load(files, types));
    const eawr::sim::InlineExecutor executor;
    const auto attached = [&](const std::shared_ptr<SpawnLog>& log) {
        auth::SessionConfig config; config.galactic_clock = true;
        auto scripts = take(content->create_scheduler(config));
        cpn::GalacticStoryPlayers players{}; players.types = {{"Hero_Probe", 70}}; players.planets = {{"ProbePlanet", 9}};
        take(cpn::register_galactic_object_bindings(scripts, players, std::make_shared<cpn::GalacticStoryLink>()));
        take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(log), 8));
        eawr::sim::galactic::CensusObject actor{}; actor.id = 42; actor.original_type = actor.current_type = 7;
        expect(take(content->reconcile(scripts, std::vector{actor}, executor)).empty(), "attach a scripted orbital fixture");
        expect(take(content->service(scripts, 1, executor)).diagnostics.empty(), "prepare the attached object script");
        return take(content->service(scripts, 2, executor)).diagnostics;
    };
    auto log = std::make_shared<SpawnLog>();
    expect(attached(log).empty(), "pump the attached object script");
    expect(log->actions.size() == 2 && log->actions[0].starts_with("galactic.spawn_unit")
        && log->actions[1].starts_with("galactic.story_prevent_ai_usage"),
        "a data-authored object script reaches the placement and AI-usage callbacks");

    // #9607: like the story host, an object script's warning names which of the two refusals happened.
    auto stray_log = std::make_shared<SpawnLog>(); stray_log->missing_actor = true;
    const auto stray = attached(stray_log);
    expect(stray.size() == 1 && stray.front().code == auth::codes::script_warning
        && stray.front().message.find("not known to the AI free store") != std::string::npos,
        "an object script's Prevent_AI_Usage on an object unknown to the free store warns with its own reason");
    auto human_log = std::make_shared<SpawnLog>(); human_log->ai_owner = false;
    const auto human = attached(human_log);
    expect(human.size() == 1 && human.front().code == auth::codes::script_warning
        && human.front().message.find("the owner has no initialized AI pool") != std::string::npos,
        "an object script's Prevent_AI_Usage for an owner without an AI pool warns with its own reason");
}

cpn::GalacticStoryPlayers spawn_roster() {
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.types = {{"Hero_Probe", 70}, {"Other_Probe", 71}};
    players.planets = {{"Planet_Probe", 9}};
    return players;
}

Scripted run_spawn(const std::filesystem::path& root, const std::string& name, const std::string& body,
    const std::shared_ptr<SpawnLog>& log, const eawr::sim::PartitionExecutor& executor = eawr::sim::InlineExecutor{},
    std::shared_ptr<const eawr::sim::galactic::GalacticSnapshot> world = {},
    std::shared_ptr<const cpn::GalacticObjectQueryCatalog> catalog = {}, const std::shared_ptr<cpn::GalacticStoryLink>& link = {}) {
    const auto data = root / name / "loose";
    std::filesystem::remove_all(root / name);
    write(data / "scripts" / "story" / "Rand_Script.lua", body);
    eawr::vfs::MountSpec mount; mount.layer_id = "story-spawn-" + name; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    auto subs = std::vector<st::SubPlotDef>{sub("R.xml", "Rand_Script", {})};
    auto content = take(cpn::GalacticStoryScripts::load(files, subs));
    auto roster = spawn_roster();
    roster.object_query_catalog = std::move(catalog);
    auto scripts = take(cpn::create_galactic_story_scheduler(*content, story_config(4242), true, roster,
        world ? auth::GalacticSnapshotReader([world] { return world; }) : auth::GalacticSnapshotReader{}, {}, link));
    if (log) take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(log), 16));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(scripts, *content, notes));
    auth::ServiceOptions options; options.time_tick = 1;
    auto report = take(scripts.service(executor, options));
    const auto instance = content->find("R.xml")->instance;
    return Scripted{std::move(content), std::move(subs), std::move(scripts), std::move(report), instance};
}
std::uint64_t handle_id(Scripted& run, std::string_view name) {
    const auto value = take(run.scripts.read_global(run.instance, name));
    const auto* handle = value ? std::get_if<auth::Handle>(&value->data) : nullptr;
    return handle ? handle->id : 0;
}
std::size_t spawn_count(const SpawnLog& log) {
    return static_cast<std::size_t>(std::count_if(log.actions.begin(), log.actions.end(),
        [](const auto& row) { return row.rfind("galactic.spawn_unit", 0) == 0; }));
}

// WST-56 (#8703): a planet handle reads as its name in a plot parameter; another object's handle never does, as it shares the
// planets' ID space without sharing an ID, so its call is a script error and stages nothing.
struct PlotLog final : cpn::GalacticStorySink {
    explicit PlotLog(std::vector<st::PlotCommand>& out) : commands(&out) {}
    eawr::core::Result<void> plot(const st::PlotCommand& command) override {
        commands->push_back(command);
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<void> notify(const st::TextNotice&) override { return eawr::core::Result<void>::success(); }
    void clear_flag(st::Player, std::uint64_t, std::string_view) override {}
    bool flag(st::Player, std::uint64_t, std::string_view) const override { return false; }
    std::vector<st::PlotCommand>* commands;
};
void plot_parameter_handles(const std::filesystem::path& root) {
    std::vector<st::PlotCommand> commands;
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    link->bind(std::vector<st::SubPlotDef>{sub("Edited.xml", "", {start_event("Travel")})}, std::make_unique<PlotLog>(commands));
    const auto run_with = [&](const std::string& name, const std::string& call) {
        commands.clear();
        auto run = run_spawn(root, name, R"LUA(
function main()
    local planet = FindPlanet("Planet_Probe")
    local unit = Spawn_Unit(Find_Object_Type("Hero_Probe"), planet, Find_Player("Copper"))[1]
    Spawned = unit ~= nil
    )LUA" + call + "\nend\n", std::make_shared<SpawnLog>(), eawr::sim::InlineExecutor{}, {}, {}, link);
        expect(flag_global(run, "Spawned") || run.scripts.instances().empty(), "the script reaches its plot edit");
        take(link->commit(run.first));
        return count_code(run.first, auth::codes::script_error);
    };
    const std::string event = "Get_Story_Plot(\"Edited.xml\").Get_Event(\"Travel\")";
    expect(run_with("parameter_planet", event + ".Set_Event_Parameter(0, planet)") == 0 && commands.size() == 1
        && commands[0].values == std::vector<std::string>{"PLANET_PROBE"}, "a planet handle becomes the planet's name");
    expect(run_with("parameter_type", event + ".Set_Reward_Parameter(1, Find_Object_Type(\"Hero_Probe\"))") == 0 && commands.size() == 1
        && commands[0].values == std::vector<std::string>{"HERO_PROBE"}, "a type handle becomes the type's name");
    for (const auto* setter : {"Set_Event_Parameter", "Set_Reward_Parameter"})
        expect(run_with(std::string("parameter_unit_") + setter, event + "." + setter + "(0, unit)") > 0 && commands.empty(),
            std::string(setter) + " refuses a unit handle and stages nothing");
}

void spawn_bindings(const std::filesystem::path& root) {
    // Find_Object_Type: case-insensitive original type names; nil for an unknown name; a non-string ends the script.
    auto lookup = run_spawn(root, "find_type", R"LUA(
function main()
    A = Find_Object_Type("hero_probe")
    Same = rawequal(A, Find_Object_Type("HERO_PROBE", "ignored"))
    Missing = Find_Object_Type("Absent") == nil
end
)LUA", nullptr);
    expect(lookup.first.diagnostics.empty() && handle_id(lookup, "A") == 70 && flag_global(lookup, "Same") && flag_global(lookup, "Missing"),
        "Find_Object_Type resolves original type names case-insensitively and returns nil for an unknown one");
    auto bad_name = run_spawn(root, "find_type_bad", "function main() Find_Object_Type(false) end", nullptr);
    expect(count_code(bad_name.first, auth::codes::invalid_request) == 1 && bad_name.scripts.instances().empty(),
        "Find_Object_Type with a non-string diagnoses and ends the script");

    // GA-15: an object created earlier in the same step is valid at once; one nothing knows is not, with or without a batch.
    {
        namespace gc = eawr::sim::galactic;
        gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 2;
        const auto galaxy = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape))).snapshot();
        auto valid_log = std::make_shared<SpawnLog>();
        auto spawned = run_spawn(root, "valid_step", R"LUA(
function main()
    local unit = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))[1]
    NewValid = unit.Is_Valid()
    UnknownInvalid = not FindPlanet("Planet_Probe").Is_Valid()
end
)LUA", valid_log, eawr::sim::InlineExecutor{}, galaxy);
        expect(spawned.first.diagnostics.empty() && flag_global(spawned, "NewValid") && flag_global(spawned, "UnknownInvalid"),
            "GA-15 an object spawned earlier in the same step is valid, one the batch does not know is not");
        auto bare = run_spawn(root, "valid_bare", "function main() Invalid = FindPlanet(\"Planet_Probe\").Is_Valid() == false end", nullptr,
            eawr::sim::InlineExecutor{}, galaxy);
        expect(bare.first.diagnostics.empty() && flag_global(bare, "Invalid"), "GA-15 a host without a story batch answers from the completed world alone");
    }

    // #10714 / GOL-09: every method a script calls next answers a unit spawned in the same step, on every worker count.
    {
        namespace gc = eawr::sim::galactic;
        gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 2;
        const auto galaxy = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape))).snapshot();
        cpn::GalacticObjectQueryCatalog vocabulary;
        vocabulary.categories.emplace("CORVETTE", 4);
        vocabulary.properties.emplace("BIG", 2);
        vocabulary.types.emplace(70, cpn::GalacticObjectQueryType{70, "Hero_Probe", 4, 2, true});
        const auto catalog = std::make_shared<const cpn::GalacticObjectQueryCatalog>(std::move(vocabulary));
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto run = run_spawn(root, "spawn_methods_" + std::to_string(workers), R"LUA(
function main()
    local unit = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))[1]
    Category = unit.Is_Category("Corvette")
    Property = unit.Has_Property("Big")
    Typed = unit.Get_Type() == Find_Object_Type("Hero_Probe") and unit.Get_Game_Scoring_Type() == Find_Object_Type("Hero_Probe")
    Owned = unit.Get_Owner() == Find_Player("Copper")
    Parent = unit.Get_Parent_Object()
end
)LUA", std::make_shared<SpawnLog>(), executor, galaxy, catalog);
            expect(run.first.diagnostics.empty() && flag_global(run, "Category") && flag_global(run, "Property")
                && flag_global(run, "Typed") && flag_global(run, "Owned") && handle_id(run, "Parent") == 800,
                "GOL-09 the methods answer a unit of the same step, case " + std::to_string(workers));
        }
    }

    // OPC-22: a story script's Stop_All_Music stages one request; with an argument it warns and stages nothing.
    {
        auto run = run_spawn(root, "stop_music", "function main() Stop_All_Music() Stop_All_Music(1) Done = true end", nullptr);
        const auto stops = std::count_if(run.first.commands.begin(), run.first.commands.end(),
            [](const auto& command) { return command.verb == cpn::verb_stop_all_music; });
        expect(flag_global(run, "Done") && stops == 1 && count_code(run.first, auth::codes::script_warning) == 1,
            "OPC-22 Stop_All_Music is bound for galactic story scripts");
    }

    // OPC-23: Resume_Mode_Based_Music likewise. A mod's victory script calls it right before it raises the victory event.
    {
        auto run = run_spawn(root, "resume_music",
            "function main() Resume_Mode_Based_Music() Resume_Mode_Based_Music(1) Done = true end", nullptr);
        const auto resumes = std::count_if(run.first.commands.begin(), run.first.commands.end(),
            [](const auto& command) { return command.verb == cpn::verb_resume_mode_music; });
        expect(flag_global(run, "Done") && resumes == 1 && count_code(run.first, auth::codes::script_warning) == 1,
            "OPC-23 Resume_Mode_Based_Music is bound for galactic story scripts");
    }

    // Spawn_Unit + Prevent_AI_Usage: the native action sees (player, planet, type); the script gets a one-element table.
    const std::string good = R"LUA(
function main()
    local list = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))
    Count = table.getn(list)
    Unit = list[1]
    Unit.Prevent_AI_Usage(true)
    Done = true
end
)LUA";
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto log = std::make_shared<SpawnLog>();
        auto run = run_spawn(root, "spawn_" + std::to_string(workers), good, log, executor);
        expect(run.first.diagnostics.empty() && flag_global(run, "Done") && integer_global(run, "Count") == 1 && handle_id(run, "Unit") == 500,
            "RGC-178 Spawn_Unit returns a one-element table holding the new object");
        expect(log->actions == (std::vector<std::string>{"galactic.spawn_unit:2/1:1/9:3/70", "galactic.story_prevent_ai_usage:1/500"}),
            "RGC-176 the creation takes the given player, the given planet and the type; Prevent_AI_Usage targets the new object");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "Spawn_Unit scripts agree across worker counts");
    }

    // A human owner has no AI pool: Prevent_AI_Usage warns and the script goes on.
    auto human_log = std::make_shared<SpawnLog>(); human_log->ai_owner = false;
    auto human = run_spawn(root, "spawn_human", good, human_log);
    expect(flag_global(human, "Done") && count_code(human.first, auth::codes::script_warning) == 1 && human.scripts.instances().size() == 1,
        "Prevent_AI_Usage for an owner without an AI pool is a warning, not a script error");

    // An object the free store does not know is a different warning from a missing pool.
    auto stray_log = std::make_shared<SpawnLog>(); stray_log->missing_actor = true;
    auto stray = run_spawn(root, "spawn_stray_actor", good, stray_log);
    expect(flag_global(stray, "Done") && count_code(stray.first, auth::codes::script_warning) == 1
        && stray.first.diagnostics.front().message.find("free store") != std::string::npos
        && human.first.diagnostics.front().message.find("AI pool") != std::string::npos,
        "Prevent_AI_Usage on an object unknown to the free store warns with its own reason");

    // Hash scope: only content that names Spawn_Unit or Prevent_AI_Usage asks for the ordered native service.
    const auto scope_content = [&](const std::string& name, const std::string& body) {
        const auto data = root / name / "loose";
        std::filesystem::remove_all(root / name);
        write(data / "scripts" / "story" / "Rand_Script.lua", body);
        eawr::vfs::MountSpec mount; mount.layer_id = "story-scope-" + name; mount.data_root = data;
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        const std::vector<st::SubPlotDef> plots{sub("R.xml", "Rand_Script", {})};
        return take(cpn::GalacticStoryScripts::load(files, plots));
    };
    expect(!scope_content("scope_plain", "function main() Plain = FindPlanet('Planet_Probe') end")->uses_immediate_effects()
        && !scope_content("scope_lookalike", "function main() My_Spawn_Unit_Count = 1 end")->uses_immediate_effects(),
        "a story without the creation bindings keeps the partitioned service (negative control)");
    expect(scope_content("scope_spawn", good)->uses_immediate_effects()
        && scope_content("scope_prevent", "function main() local o = Find_First_Object('X') o.Prevent_AI_Usage(true) end")->uses_immediate_effects(),
        "a story naming Spawn_Unit or Prevent_AI_Usage asks for the ordered native service");
    // The instance bound follows the story's own count (no AI-sized bound): three scripted sub-plots bind with a limit of three.
    {
        const auto data = root / "scope_three" / "loose";
        std::filesystem::remove_all(root / "scope_three");
        for (const char* name : {"A_Script", "B_Script", "C_Script"}) write(data / "scripts" / "story" / (std::string(name) + ".lua"), good);
        eawr::vfs::MountSpec mount; mount.layer_id = "story-scope-three"; mount.data_root = data;
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        const std::vector<st::SubPlotDef> plots{sub("A.xml", "A_Script", {}), sub("B.xml", "B_Script", {}), sub("C.xml", "C_Script", {})};
        auto content = take(cpn::GalacticStoryScripts::load(files, plots));
        auto scripts = take(cpn::create_galactic_story_scheduler(*content, story_config(4242), true, spawn_roster()));
        take(scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(std::make_shared<SpawnLog>()), content->entries().size()));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(scripts, *content, notes));
        auth::ServiceOptions options; options.time_tick = 1;
        take(scripts.service(eawr::sim::InlineExecutor{}, options));
        expect(content->entries().size() == 3 && scripts.instances().size() == 3, "all three story instances load and run under the story-sized bound");
    }
    {
        const auto fixture = scoring_fixture(root, "scope_scorer", std::string(scoring_constants),
            "function Base_Definitions() end\nfunction main() while true do coroutine.yield(true) end end\n",
            false, "function Base_Definitions() end\nfunction main() end\n");
        auto scripts = take(cpn::create_galactic_story_scheduler(*fixture.content, story_config(4242), true, spawn_roster()));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(scripts, *fixture.content, notes));
        const auto bound = scripts.set_immediate_effect_host(std::make_shared<SpawnHost>(std::make_shared<SpawnLog>()),
            fixture.content->immediate_instance_limit());
        expect(bound && scripts.instances().size() == 2 && fixture.content->immediate_instance_limit() == 2,
            "the ordered story bound includes the resident scorer and its plot instance");
    }

    // RGC-176 error paths: nothing is created, the script ends with a named diagnostic.
    const std::vector<std::pair<std::string, std::string>> refusals{
        {"no_type", "Spawn_Unit(Find_Object_Type('Absent'), FindPlanet('Planet_Probe'), Find_Player('Copper'))"},
        {"no_planet", "Spawn_Unit(Find_Object_Type('Hero_Probe'), FindPlanet('Absent'), Find_Player('Copper'))"},
        {"no_player", "Spawn_Unit(Find_Object_Type('Hero_Probe'), FindPlanet('Planet_Probe'), nil)"},
        {"two_arguments", "Spawn_Unit(Find_Object_Type('Hero_Probe'), FindPlanet('Planet_Probe'))"},
        {"swapped", "Spawn_Unit(Find_Object_Type('Hero_Probe'), Find_Player('Copper'), FindPlanet('Planet_Probe'))"},
        {"string_type", "Spawn_Unit('Hero_Probe', FindPlanet('Planet_Probe'), Find_Player('Copper'))"},
    };
    for (const auto& [name, call] : refusals) {
        auto log = std::make_shared<SpawnLog>();
        auto run = run_spawn(root, "refuse_" + name, "function main()\n" + call + "\nReached = true\nend\n", log);
        expect(count_code(run.first, auth::codes::invalid_request) == 1 && spawn_count(*log) == 0 && run.scripts.instances().empty(),
            "RGC-176 " + name + " raises a named script error and creates nothing");
    }
    // The planet must be a planet: a created object is not one.
    auto not_planet_log = std::make_shared<SpawnLog>();
    auto not_planet = run_spawn(root, "refuse_object_planet", R"LUA(
function main()
    local t = Find_Object_Type("Hero_Probe")
    local list = Spawn_Unit(t, FindPlanet("Planet_Probe"), Find_Player("Copper"))
    Spawn_Unit(t, list[1], Find_Player("Copper"))
    Reached = true
end
)LUA", not_planet_log);
    expect(count_code(not_planet.first, auth::codes::invalid_request) == 1 && not_planet.scripts.instances().empty() && spawn_count(*not_planet_log) == 1,
        "RGC-176 a non-planet object as the second argument creates nothing");

    // RGC-178: a null creation is a warning and no table.
    auto null_log = std::make_shared<SpawnLog>(); null_log->null_creation = true;
    auto null_run = run_spawn(root, "spawn_null", R"LUA(
function main()
    Result = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))
    Done = true
end
)LUA", null_log);
    expect(flag_global(null_run, "Done") && count_code(null_run.first, auth::codes::script_warning) == 1
        && handle_id(null_run, "Result") == 0 && integer_global(null_run, "Result") == -1,
        "RGC-178 a null creation warns and returns no table");

    // L-57: Prevent_AI_Usage needs an object and a Boolean.
    auto prevent_log = std::make_shared<SpawnLog>();
    auto prevent = run_spawn(root, "prevent_bad", R"LUA(
function main()
    local list = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))
    list[1].Prevent_AI_Usage("yes")
    Reached = true
end
)LUA", prevent_log);
    const auto thread_ended = [](const Scripted& run) {
        const auto slots = run.scripts.thread_slots(run.instance);
        return slots && std::none_of(slots.value().begin(), slots.value().end(), [](bool live) { return live; });
    };
    expect(!prevent.first.diagnostics.empty() && prevent.scripts.retired_instances().empty() && thread_ended(prevent)
        && prevent.first.diagnostics.front().message.find("thread ") == 0
        && std::none_of(prevent_log->actions.begin(), prevent_log->actions.end(), [](const auto& row) { return row.rfind("galactic.story_prevent", 0) == 0; }),
        "Prevent_AI_Usage without a Boolean is a script error and changes nothing");

    // Without the ordered native shadow (no AI runtime) creation faults by name instead of pretending.
    auto bare = run_spawn(root, "spawn_no_host", good, nullptr);
    expect(!bare.first.diagnostics.empty() && bare.scripts.retired_instances().empty() && thread_ended(bare)
        && bare.first.diagnostics.front().message.find("native shadow") != std::string::npos,
        "Spawn_Unit without a native shadow host is a script error naming the missing host: its thread ends before anything is created");
}
// GA-08..13: a scripted start (a mod's starting forces) walks every planet, reads its owner and the owner's faction, asks
// perception equations about it and spawns by combat rating. Synthetic names and values only.
// The scoring module is a resident instance of the story scheduler, so a planet's Get_Type().Get_Name() made from its Galactic mode start
// (stock-style mod scoring scripts build their active-planet table that way) is answered by the same bindings as the plot's.
void scoring_planet_type(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 3;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const std::shared_ptr<const gc::GalacticSnapshot> published = world.snapshot();
    std::vector<gc::PlanetId> ids;
    for (const auto& row : published->planets()) ids.push_back(row.id);
    std::sort(ids.begin(), ids.end());
    const std::string module =
        "function Game_Mode_Starting_Event(mode, map)\n"
        "  local planets = FindPlanet.Get_All_Planets()\n"
        "  GlobalValue.Set(\"SCORING_PLANET\", planets[1].Get_Type().Get_Name())\n"
        "  GlobalValue.Set(\"SCORING_CATEGORY\", planets[1].Is_Category(\"Corvette\"))\n"
        "end\n";
    const auto fixture = scoring_fixture(root, "planet-type", std::string(scoring_constants), module, true, {}, false);
    expect(fixture.content->uses_object_query(), "scoring-only Is_Category requests the object vocabulary");
    cpn::GalacticStoryPlayers players;
    cpn::GalacticObjectQueryCatalog catalog;
    catalog.categories.emplace("CORVETTE", 4);
    catalog.types.emplace(95, cpn::GalacticObjectQueryType{95, "Scoring_Planet", 4, 0, true});
    players.object_query_catalog = std::make_shared<const cpn::GalacticObjectQueryCatalog>(std::move(catalog));
    players.campaign_name = "Test_Campaign";
    for (const auto id : ids) players.planet_types.emplace(id, std::pair<std::string, gc::TypeId>{"Scoring_Planet", 95});
    auth::SessionConfig config;
    config.seed = 79; config.galactic_clock = true; config.tick_duration = {1, 30};
    auto scripts = take(cpn::create_galactic_story_scheduler(*fixture.content, config, false, players, [published] { return published; }));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(scripts, *fixture.content, notes, players.campaign_name));
    auth::ServiceOptions options; options.time_tick = scripts.completed_tick() + 1;
    const auto report = take(scripts.service(eawr::sim::InlineExecutor{}, options));
    std::string seen;
    bool category_seen = false;
    for (const auto& command : report.commands)
        if (command.verb == auth::global_value_command && command.arguments.size() == 2)
            if (const auto* name = std::get_if<std::string>(&command.arguments[0].data); name && *name == "SCORING_CATEGORY")
                if (const auto* value = std::get_if<bool>(&command.arguments[1].data)) category_seen = *value;
    expect(category_seen, "the scoring-only module reads the planet type category mask");
    for (const auto& command : report.commands)
        if (command.verb == auth::global_value_command && command.arguments.size() == 2)
            if (const auto* name = std::get_if<std::string>(&command.arguments[0].data); name && *name == "SCORING_PLANET")
                if (const auto* value = std::get_if<std::string>(&command.arguments[1].data)) seen = *value;
    std::string noted;
    for (const auto& note : notes) noted += " [" + note + "]";
    expect(seen == "SCORING_PLANET", "the scoring instance reads a planet's type name through Get_Type().Get_Name() (saw '" + seen + "', notes:" + noted + ")");
}

// GOL-23 (#13009): Can_Move by fleet behaviour and direct parent, over every kind of object, in the story host.
void story_can_move(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    using Role = gc::ActorCombatRole;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    const auto planet = base->planets().front().id;
    constexpr eawr::sim::EntityId orbiting = 5000, flying = 5001, squadron = 5002, transport = 5003, landed = 5004, company = 5005;
    struct Case { std::string name; eawr::sim::EntityId id; Role role; gc::PlanetId planet; eawr::sim::EntityId container; bool can_move; };
    const std::vector<Case> cases{ // ascending identity
        {"Fleet_At_Planet", orbiting, Role::fleet, planet, planet, true},
        {"Fleet_Between_Planets", flying, Role::fleet, 0, 0, false},
        {"Squadron_In_Fleet", squadron, Role::squadron, planet, orbiting, false},
        {"Transport_In_Fleet", transport, Role::transport, planet, orbiting, false},
        {"Transport_Landed", landed, Role::transport, planet, planet, false},
        {"Company_In_Transport", company, Role::ordinary, planet, landed, false},
        {"Company_Member", 5006, Role::ordinary, planet, company, false},
        {"Ship_In_Orbit", 5007, Role::ordinary, planet, orbiting, false},
        {"Ship_In_Flight", 5008, Role::ordinary, 0, flying, false},
        {"Craft_In_Squadron", 5009, Role::ordinary, planet, squadron, false},
        {"Station", 5010, Role::ordinary, planet, planet, false},
        {"Fleet_Kind_Squadron_At_Planet", 5011, Role::fleet, planet, planet, true},
        {"Fleet_Kind_Squadron_In_Fleet", 5012, Role::fleet, planet, orbiting, false},
        {"Fleet_Held_By_Nothing_At_Planet", 5013, Role::fleet, planet, 0, true},
    };
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.planets = {{"Probe_Planet", planet}};
    std::vector<gc::CensusObject> actors;
    std::string body = R"LUA(
Wrong = ""
Done = false
function Check(name, object, want)
    if object == nil then
        Wrong = Wrong .. name .. " not found; "
    elseif object.Can_Move() ~= want or object.Can_Move(1, "more") ~= want
            or object.Can_Move({extra = 1}) ~= want or object.Can_Move(function() end) ~= want then
        Wrong = Wrong .. name .. " answered " .. tostring(object.Can_Move()) .. "; "
    end
end
function main()
    Check("Planet", FindPlanet("Probe_Planet"), false)
)LUA";
    gc::TypeId type = 700;
    for (const auto& row : cases) {
        gc::CensusObject actor{}; actor.id = row.id; actor.original_type = actor.current_type = ++type; actor.owner = 1;
        actor.planet = row.planet; actor.container = row.container; actor.combat_role = row.role;
        actors.push_back(actor);
        players.types.emplace_back(row.name, type);
        body += "    Check(\"" + row.name + "\", Find_First_Object(\"" + row.name + "\"), " + (row.can_move ? "true" : "false") + ")\n";
    }
    body += "    Done = true\nend\n";
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::move(actors));
    const std::shared_ptr<const gc::GalacticSnapshot> published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "can_move_" + std::to_string(workers), body, false, 4242, executor, players, [&] { return published; });
        const auto wrong = take(run.scripts.read_global(run.instance, "Wrong"));
        const auto* text = wrong ? std::get_if<std::string>(&wrong->data) : nullptr;
        expect(flag_global(run, "Done") && text && text->empty() && run.first.diagnostics.empty(),
            "GOL-23 only a fleet whose direct parent is a planet can move: " + (text ? *text : std::string("no answer")));
    }
}

void story_world_reads(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    using Number = eawr::script::numeric::LuaNumber;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    std::vector<gc::PlanetId> ids;
    for (const auto& row : base->planets()) ids.push_back(row.id);
    std::sort(ids.begin(), ids.end());
    const auto owner_of = [&](gc::PlanetId id) {
        for (const auto& row : base->planets()) if (row.id == id) return row.owner;
        return gc::PlayerId{};
    };
    gc::CensusObject unit{}; unit.id = 40; unit.original_type = 70; unit.current_type = 70; unit.owner = 2; unit.planet = ids.front();
    gc::CensusObject passenger = unit; passenger.id = 41; passenger.original_type = passenger.current_type = 71; passenger.container = 40;
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector<gc::CensusObject>{unit, passenger});
    const std::shared_ptr<const gc::GalacticSnapshot> published = gc::GalacticSnapshot::native_view(base, std::move(changes));

    const auto data = root / "equations" / "loose";
    std::filesystem::remove_all(root / "equations");
    write(data / "xml" / "ai" / "perceptualequations" / "probe.xml", "<?xml version=\"1.0\" ?>\n<Equations>\n"
        "\t<Probe_Wealthy>\n\t\tVariable_Target.BaseIncome > 0.5\n\t</Probe_Wealthy>\n"
        "\t<Probe_Surface>\n\t\tVariable_Target.IsSurfaceAccessible\n\t</Probe_Surface>\n"
        "\t<Probe_Type>\n\t\tVariable_Target.Type.IsType {Parameter_Type = \"Other\", Parameter_Type = \"Probe_Planet\"}\n\t</Probe_Type>\n"
        "\t<Probe_Age>\n\t\tGame.Age\n\t</Probe_Age>\n"
        "\t<Probe_MaxStarbase>\n\t\tVariable_Target.MaxStarbaseLevelUnnormalized\n\t</Probe_MaxStarbase>\n"
        // WGA-288: the player's own original identities, a requested count, a complete-only flag and a type nothing carries.
        "\t<Probe_Has>\n\t\t(Variable_Self.HasUnit {Parameter_Type = \"Probe_Ship\", Parameter_Only_Consider_Complete = 1.0})\n\t</Probe_Has>\n"
        "\t<Probe_Has_Two>\n\t\t(Variable_Self.HasUnit {Parameter_Type = \"Probe_Ship\", Parameter_Count = 2})\n\t</Probe_Has_Two>\n"
        "\t<Probe_Has_None>\n\t\t(Variable_Self.HasUnit {Parameter_Type = \"No_Such_Type\"})\n\t</Probe_Has_None>\n"
        "\t<Probe_Has_Zero>\n\t\t(Variable_Self.HasUnit {Parameter_Type = \"No_Such_Type\", Parameter_Count = 0})\n\t</Probe_Has_Zero>\n"
        // GOL-17: lookups left to the AI's perception code (WGA-286/287/514), and one that depends on a campaign's history.
        "\t<Probe_Yards>\n\t\tVariable_Self.StructureCount {Parameter_Type = \"Probe_Yard\"}\n\t</Probe_Yards>\n"
        "\t<Probe_Yards_Done>\n\t\tVariable_Self.StructureCount {Parameter_Type = \"Probe_Yard\", Parameter_Only_Consider_Complete = 1}\n\t</Probe_Yards_Done>\n"
        "\t<Probe_Human_Yards>\n\t\tVariable_Human.StructureCount {Parameter_Type = \"Probe_Yard\"}\n\t</Probe_Human_Yards>\n"
        "\t<Probe_Controlled>\n\t\tVariable_Self.PlanetsControlledUnnormalized\n\t</Probe_Controlled>\n"
        "\t<Probe_Slots>\n\t\tVariable_Target.MaxStructureSlotsUnnormalized\n\t</Probe_Slots>\n"
        "\t<Probe_Converted>\n\t\tVariable_Target.TimeSinceConversion\n\t</Probe_Converted>\n"
        "\t<Probe_Fought>\n\t\tVariable_Target.TimeSinceSpaceConflict\n\t</Probe_Fought>\n"
        "\t<Probe_Landed>\n\t\tVariable_Target.TimeSinceGroundConflict\n\t</Probe_Landed>\n"
        "\t<Probe_Defended>\n\t\tVariable_Self.TimeSinceSpaceDefender\n\t</Probe_Defended>\n"
        "\t<Probe_Attacked>\n\t\tVariable_Self.TimeSinceSpaceAttacker\n\t</Probe_Attacked>\n"
        "\t<Probe_Human_Defended>\n\t\tVariable_Human.TimeSinceSpaceDefender\n\t</Probe_Human_Defended>\n"
        // WGA-428: a planet hint the player's markup authors, one only its hint set defaults, and one neither names.
        "\t<Probe_Hint>\n\t\tVariable_Target.Hints.PriorityTarget\n\t</Probe_Hint>\n"
        "\t<Probe_Hint_Default>\n\t\tVariable_Target.Hints.Chokepoint\n\t</Probe_Hint_Default>\n"
        "\t<Probe_Hint_Unknown>\n\t\tVariable_Target.Hints.NoSuchHint\n\t</Probe_Hint_Unknown>\n</Equations>\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-world-equations"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));

    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.players[1].neutral = true;
    players.types = {{"Probe_Ship", 70}, {"Probe_Passenger", 71}};
    players.planets = {{"Probe_Planet", ids[0]}, {"Other_Planet", ids[1]}};
    players.type_combat_ratings.emplace(70, Number(125));
    players.type_tech_levels.emplace(70, 2);
    players.type_base_levels.emplace(70, 2);
    players.type_build_costs.emplace(70, take(eawr::sim::math::Fixed::from_decimal("600")));
    players.type_score_costs.emplace(70, take(eawr::sim::math::Fixed::from_decimal("250")));
    players.type_reach.emplace(70, cpn::GalacticStoryPlayers::TypeReach{Number(400), Number(25)});
    // Planet type identities: two planets of one authored type, the third of another (the identities Find_Object_Type answers).
    players.planet_types.emplace(ids[0], std::pair<std::string, gc::TypeId>{"Probe_Planet", 91});
    players.planet_types.emplace(ids[1], std::pair<std::string, gc::TypeId>{"Probe_Planet", 91});
    if (ids.size() > 2) players.planet_types.emplace(ids[2], std::pair<std::string, gc::TypeId>{"Other_Planet", 92});
    players.planet_base_income.emplace(ids[0], Number::from_repr(std::bit_cast<std::uint64_t>(0.75)));
    players.planet_base_income.emplace(ids[1], Number::from_repr(std::bit_cast<std::uint64_t>(0.25)));
    players.perception = take(cpn::GalacticObjectPerception::load(files));
    {
        cpn::GalacticObjectQueryCatalog vocabulary;
        vocabulary.types.emplace(70, cpn::GalacticObjectQueryType{70, "PROBE_SHIP", 4, 2, true, true});
        vocabulary.types.emplace(91, cpn::GalacticObjectQueryType{91, "PROBE_PLANET", 8, 0, true});
        vocabulary.names = {{"PROBE_SHIP", 70}};
        vocabulary.categories = {{"CORVETTE", 4}, {"FRIGATE", 8}};
        vocabulary.properties = {{"PROBEIMMUNE", 2}, {"PROBEOTHER", 16}};
        players.object_query_catalog = std::make_shared<const cpn::GalacticObjectQueryCatalog>(std::move(vocabulary));
    }
    const std::string body = R"LUA(
function main()
    local listed = FindPlanet.Get_All_Planets()
    Count = table.getn(listed)
    -- Newest first: the two named planets are the oldest, so they close the list.
    NewestFirst = listed[Count] == FindPlanet("Probe_Planet") and listed[Count - 1] == FindPlanet("Other_Planet")
    local planets = {}
    for i = Count, 1, -1 do table.insert(planets, listed[i]) end
    for i = 2, Count do if planets[i - 1] == planets[i] then NewestFirst = false end end
    local owner = planets[1].Get_Owner()
    OwnerFaction = owner.Get_Faction_Name()
    OwnerIsLookup = owner == Find_Player(owner.Get_Faction_Name())
    IndigoNeutral = Find_Player("Indigo").Is_Neutral()
    CopperNeutral = Find_Player("Copper").Is_Neutral()
    local ship = Find_First_Object("Probe_Ship")
    PlanetTypeName = planets[1].Get_Type().Get_Name()
    PlanetTypeIsLookup = planets[1].Get_Type() == Find_Object_Type("Probe_Planet") and planets[2].Get_Type() == planets[1].Get_Type()
    ShipTypeName = ship.Get_Type().Get_Name()
    OwnerId = owner.Get_ID()
    Game_Message("TEXT_STORY_PROBE")
    ParticleAttached = pcall(planets[1].Attach_Particle_Effect, "Probe_Ship")
    ContestedRefused = not pcall(planets[1].Set_Check_Contested_Space) and not pcall(planets[1].Set_Check_Contested_Space, 1)
    BadMessageFails = not pcall(Game_Message)
    PlanetFrigate = planets[1].Is_Category("Frigate") and not planets[1].Is_Category("Corvette")
    ShipCorvette = ship.Is_Category("Corvette")
    ShipUnion = ship.Is_Category("Frigate | corvette")
    ShipNotFrigate = not ship.Is_Category("Frigate")
    UnknownCategoryFails = not pcall(ship.Is_Category, "No_Such_Category")
    ShipProperty = ship.Has_Property("ProbeImmune") and ship.Has_Property("ProbeOther | probeimmune") and not ship.Has_Property("ProbeOther")
    UnknownPropertyFails = not pcall(ship.Has_Property, "No_Such_Property")
    ShipHero = ship.Get_Type().Is_Hero()
    PlanetHero = planets[1].Get_Type().Is_Hero()
    BuildCost = Find_Object_Type("Probe_Ship").Get_Build_Cost()
    ScoreCost = Find_Object_Type("Probe_Ship").Get_Score_Cost_Credits()
    MarkedNothing = ship.Mark_Parent_Mode_Object_For_Death() == nil and ship.Is_Valid()
    ScoreCostUnheld = Find_Object_Type("Probe_Planet").Get_Score_Cost_Credits()
    ScoringType = ship.Get_Game_Scoring_Type() == ship.Get_Type() and planets[1].Get_Game_Scoring_Type() == planets[1].Get_Type()
    EventAlert = Script.Debug_Should_Issue_Event_Alert()
    BaseLevels = Find_Object_Type("Probe_Ship").Get_Base_Level() == 2 and Find_Object_Type("Probe_Planet").Get_Base_Level() == 0
    ShipLocationIsFirst = ship.Get_Planet_Location() == planets[1]
    PlanetLocationNone = planets[1].Get_Planet_Location() == nil
    ShipOwnerIndigo = ship.Get_Owner() == Find_Player("Indigo")
    PlayersValid = owner.Is_Valid() and ship.Get_Owner().Is_Valid() and Find_Player("Copper").Is_Valid()
    local passenger = Find_First_Object("Probe_Passenger")
    ObjectsValid = ship.Is_Valid() and passenger.Is_Valid() and planets[1].Is_Valid() and planets[2].Is_Valid()
    ParentChain = passenger.Get_Parent_Object() == ship and ship.Get_Parent_Object() == planets[1] and planets[1].Get_Parent_Object() == nil
    Rating = Find_Object_Type("Probe_Ship").Get_Combat_Rating()
    MaxRange = Find_Object_Type("Probe_Ship").Get_Max_Range()
    MinRange = Find_Object_Type("Probe_Ship").Get_Min_Range()
    ReachUnheld = Find_Object_Type("Probe_Planet").Get_Max_Range()
    Level = Find_Object_Type("Probe_Ship").Get_Tech_Level()
    LevelUnheld = Find_Object_Type("Probe_Planet").Get_Tech_Level()
    Wealthy = EvaluatePerception("Probe_Wealthy", owner, planets[1])
    Poor = EvaluatePerception("Probe_Wealthy", owner, planets[2])
    ViaShip = EvaluatePerception("Probe_Wealthy", owner, ship)
    TypeMatch = EvaluatePerception("Probe_Type", owner, planets[1])
    TypeMiss = EvaluatePerception("Probe_Type", owner, planets[2])
    SurfaceFails = not pcall(EvaluatePerception, "Probe_Surface", owner, planets[1])
    NoIncomeFails = not pcall(EvaluatePerception, "Probe_Wealthy", owner, planets[3])
    DestroyedFails = not pcall(planets[1].Is_Planet_Destroyed)
    local indigo, copper = Find_Player("Indigo"), Find_Player("Copper")
    HasError = ""
    local function ask(name, who)
        local ok, value = pcall(EvaluatePerception, name, who)
        if ok then return value end
        HasError = HasError .. name .. ": " .. tostring(value) .. "; "
        return -1
    end
    OwnHas = ask("Probe_Has", indigo)
    OtherHas = ask("Probe_Has", copper)
    NeedTwo = ask("Probe_Has_Two", indigo)
    NoType = ask("Probe_Has_None", indigo)
    ZeroMet = ask("Probe_Has_Zero", copper)
    Done = true
end
)LUA";
    const auto text_of = [](auto& run, std::string_view name) {
        const auto value = take(run.scripts.read_global(run.instance, name));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string{};
    };
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "reads_" + std::to_string(workers), body, false, 4242, executor, players, [&] { return published; });
        expect(ends_after_its_pass(run_scripted(root, "owner_count_" + std::to_string(workers),
                   script_error_pass("    local planet = FindPlanet(\"Probe_Planet\")", "planet.Change_Owner()"), false, 4242, executor,
                   players, [&] { return published; })),
            "Change_Owner checks its argument count first (TL-12), a script error that ends the script (L-61)");
        // WGA-422, L-61: a name no equation defines answers nothing and the calling thread runs on, so a script that picks among
        // several names still picks and tells the story. The script then ends: the thread it created never starts.
        const auto picked = run_scripted(root, "undefined_perception_" + std::to_string(workers), R"LUA(
function Offer()
    local found = 0
    for _, name in pairs({"Has", "No_Such", "Has"}) do
        if EvaluatePerception("Probe_" .. name, Find_Player("Indigo")) == 1 then found = found + 1 end
    end
    Create_Thread("Timer")
    Story_Event("offered_" .. found)
    coroutine.yield(true)
    Story_Event("resumed")
end
function Timer() Story_Event("timer") end
function main() Create_Thread("Offer") while true do coroutine.yield(true) end end
)LUA", false, 4242, executor, players, [&] { return published; });
        std::vector<std::string> told;
        for (const auto& command : picked.first.commands)
            if (command.verb == "galactic.story_event") told.push_back(std::get<std::string>(command.arguments.at(0).data));
        const auto& ended = picked.first.removed_instances;
        expect(told == std::vector<std::string>{"offered_2"} && count_code(picked.first, auth::codes::invalid_request) == 1
                && std::find(ended.begin(), ended.end(), picked.instance) != ended.end(),
            "an undefined perception name answers nothing, the thread runs on to its yield, then the script ends (WGA-422, L-61)");
        // The other argument errors of the call take the same path; a lookup this host cannot answer still ends only its thread.
        int bad_perception = 0;
        for (const char* arguments : {"\"Probe_Has\"", "\"Probe_Has\", owner, ship, 1", "1, owner", "\"Probe_Has\", 1", "\"Probe_Has\", owner, 1"})
            expect(ends_after_its_pass(run_scripted(root, "bad_perception_" + std::to_string(bad_perception++) + "_" + std::to_string(workers),
                       script_error_pass("    local owner, ship = Find_Player(\"Indigo\"), Find_First_Object(\"Probe_Ship\")",
                           "if EvaluatePerception(" + std::string(arguments) + ") ~= nil then error('expected nil') end"), false, 4242, executor, players,
                       [&] { return published; })),
                "EvaluatePerception(" + std::string(arguments) + ") is a script error that ends the script (GA-13, L-61)");
        const auto unanswered = run_scripted(root, "unanswered_perception_" + std::to_string(workers),
            "function Ask() EvaluatePerception(\"Probe_Converted\", Find_Player(\"Indigo\"), FindPlanet(\"Probe_Planet\")) end\n"
            "function main() Create_Thread(\"Ask\") while true do coroutine.yield(true) end end\n",
            false, 4242, executor, players, [&] { return published; });
        expect(unanswered.first.diagnostics.size() == 1 && unanswered.first.removed_instances.empty()
                && unanswered.first.diagnostics.front().message.find("EvaluatePerception(Probe_Converted)") != std::string::npos,
            "a lookup this host cannot answer ends the asking thread and keeps the script (GA-13)");
        // GA-15: a unit of the completed world is invalid as soon as this step despawns it (a mod's transfer loop relies on it).
        auto removal_log = std::make_shared<SpawnLog>();
        for (const auto& actor : published->actor_records()) if (actor.original_type == 70) removal_log->first_object = actor.id;
        auto removed = run_spawn(root, "despawn_valid_" + std::to_string(workers), "function main() local ship = Find_First_Object(\"Hero_Probe\") "
            "Before = ship.Is_Valid() ship.Despawn() After = not ship.Is_Valid() end", removal_log, executor, published);
        expect(removed.first.diagnostics.empty() && flag_global(removed, "Before") && flag_global(removed, "After"),
            "GA-15 an object despawned earlier in the same step is no longer valid");
        const auto text = take(run.scripts.read_global(run.instance, "OwnerFaction"));
        const std::string expected = owner_of(ids.front()) == 1 ? "COPPER" : "INDIGO";
        expect(flag_global(run, "Done"), "the world-read script runs to its end");
        expect(integer_global(run, "Count") == static_cast<std::int64_t>(ids.size()) && flag_global(run, "NewestFirst"),
            "FindPlanet.Get_All_Planets lists every planet once, newest first (GA-08)");
        expect(text && std::get<std::string>(text->data) == expected && flag_global(run, "OwnerIsLookup"),
            "a planet's Get_Owner is its owner and Get_Faction_Name is the upper-case faction identifier (GA-09, GA-10)");
        expect(flag_global(run, "IndigoNeutral") && !flag_global(run, "CopperNeutral"), "Is_Neutral follows the faction flag (GA-10)");
        expect(text_of(run, "PlanetTypeName") == "PROBE_PLANET" && flag_global(run, "PlanetTypeIsLookup") && text_of(run, "ShipTypeName") == "PROBE_SHIP",
            "Get_Type answers a planet's original type and a unit's, the wrapper Find_Object_Type returns, and its Get_Name the stored upper-case type name (WGA-312, RGC-30)");
        expect(flag_global(run, "ParticleAttached"), "the story host binds Attach_Particle_Effect on a planet (GOL-21)");
        expect(flag_global(run, "ContestedRefused"), "GA-06 Set_Check_Contested_Space takes exactly one Boolean");
        std::size_t particles = 0;
        for (const auto& command : run.first.presentation) {
            if (command.verb != cpn::verb_particle_attach) continue;
            const auto* object = command.arguments.size() == 2 ? std::get_if<std::string>(&command.arguments[0].data) : nullptr;
            const auto* type = command.arguments.size() == 2 ? std::get_if<std::string>(&command.arguments[1].data) : nullptr;
            if (object && *object == std::to_string(ids.front()) && type && *type == "PROBE_SHIP") ++particles;
        }
        expect(particles == 1, "and publishes that planet and the particle type for the galaxy map, as presentation only (GOL-21)");
        std::size_t messages = 0;
        for (const auto& command : run.first.presentation)
            if (command.verb == cpn::verb_game_message && command.arguments.size() == 1
                    && std::get<std::string>(command.arguments[0].data) == "TEXT_STORY_PROBE") ++messages;
        expect(messages == 1, "Game_Message publishes its text key for the advisor, as presentation only (WGUI-115)");
        expect(flag_global(run, "PlanetFrigate"), "planet Is_Category uses its authored type mask");
        expect(flag_global(run, "ShipCorvette") && flag_global(run, "ShipUnion") && flag_global(run, "ShipNotFrigate")
                && flag_global(run, "UnknownCategoryFails"),
            "Is_Category tests the named category union against the unit's type and refuses an unknown name (EX-56)");
        expect((integer_global(run, "OwnerId") == 1 || integer_global(run, "OwnerId") == 2) && flag_global(run, "BadMessageFails"),
            "Player.Get_ID answers the player's identity and Game_Message takes exactly one text key");
        expect(flag_global(run, "ShipLocationIsFirst") && flag_global(run, "PlanetLocationNone"),
            "Get_Planet_Location answers the planet a unit is at and nothing for a planet (GA-06)");
        expect(flag_global(run, "ShipOwnerIndigo"), "a unit's Get_Owner is the unit's owner (GA-09)");
        expect(flag_global(run, "PlayersValid"), "a player of the campaign is valid, so the data's TestValid accepts an owner (GOL-15)");
        expect(flag_global(run, "ShipProperty") && flag_global(run, "UnknownPropertyFails"),
            "Has_Property tests the named property union against the unit's type and refuses an unknown name (EX-56)");
        expect(flag_global(run, "ShipHero") && !flag_global(run, "PlanetHero"), "Type.Is_Hero answers the type's hero fact (WTA-36)");
        expect(integer_global(run, "BuildCost") == 600, "Type.Get_Build_Cost answers the authored credit cost (RGC-125)");
        expect(integer_global(run, "ScoreCost") == 250 && integer_global(run, "ScoreCostUnheld") == 0,
            "Type.Get_Score_Cost_Credits answers the authored score cost, 0 without one (WBF-45)");
        expect(flag_global(run, "MarkedNothing"), "a galactic object has no parent-mode counterpart to mark: nothing happens (GA-06)");
        expect(flag_global(run, "ScoringType"), "Get_Game_Scoring_Type answers a galactic object's original type (WGP-117)");
        expect(!flag_global(run, "EventAlert"), "the event pump's debug question answers false");
        expect(flag_global(run, "BaseLevels"), "Type.Get_Base_Level answers the authored level, 0 without one (SSU-01)");
        expect(flag_global(run, "ObjectsValid"), "a live unit, a passenger and a planet are valid objects (GA-15)");
        expect(flag_global(run, "ParentChain"),
            "a passenger's parent is its carrier, a unit nothing holds is parented to its planet, a planet has no parent (GA-16)");
        expect(integer_global(run, "Rating") == 125, "Get_Combat_Rating answers the type's combat power metric (GA-12)");
        expect(integer_global(run, "MaxRange") == 400 && integer_global(run, "MinRange") == 25 && integer_global(run, "ReachUnheld") == 0,
            "Get_Max_Range and Get_Min_Range answer the type's authored targeting reach, and a type without the facts answers 0 (GA-14)");
        expect(integer_global(run, "Level") == 2 && integer_global(run, "LevelUnheld") == 0,
            "Type.Get_Tech_Level answers the type's Tech_Level, and 0 for a type without one (GA-20)");
        expect(integer_global(run, "Wealthy") == 1 && integer_global(run, "Poor") == 0 && integer_global(run, "ViaShip") == 1,
            "EvaluatePerception reads the campaign's base income for a planet, and for a unit its planet (GA-13)");
        expect(integer_global(run, "TypeMatch") == 1 && integer_global(run, "TypeMiss") == 0,
            "Type.IsType matches a later authored type and rejects an absent type (WGA-511)");
        expect(flag_global(run, "SurfaceFails") && flag_global(run, "NoIncomeFails") && flag_global(run, "DestroyedFails"),
            "a lookup the completed world cannot answer is a script error, never a made-up number (GA-11, GA-13)");
        const auto has_error = take(run.scripts.read_global(run.instance, "HasError"));
        expect(integer_global(run, "OwnHas") == 1 && integer_global(run, "OtherHas") == 0 && integer_global(run, "NeedTwo") == 0
            && integer_global(run, "NoType") == 0 && integer_global(run, "ZeroMet") == 1,
            std::string("script said [") + (has_error && std::get_if<std::string>(&has_error->data) ? *std::get_if<std::string>(&has_error->data) : std::string("-")) + "]; Variable_Self.HasUnit counts the player's own original identities against the requested count; an unknown type matches nothing; a count of zero is met (WGA-288)");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "story world reads agree across worker counts");
    }
    gc::GalacticClock clock; clock.galactic_frame = 90;
    gc::ProductionSetup production; gc::PlanetProduction planet; planet.planet = ids.front(); planet.maximum_space_level = 4;
    production.planets.push_back(planet);
    const auto timed = std::make_shared<gc::GalacticSnapshot>(90, clock,
        std::vector<gc::GalacticPlayer>(base->players().begin(), base->players().end()),
        std::vector<gc::Planet>(base->planets().begin(), base->planets().end()), std::vector<gc::Route>{},
        std::vector<gc::Fleet>{}, std::vector<gc::GalacticEvent>{}, std::nullopt, std::nullopt, nullptr,
        std::nullopt, std::vector<gc::Seat>{}, std::nullopt, production);
    players.logical_fps = 60;
    const std::string timing = R"LUA(
function main()
    local owner = Find_Player("Copper")
    Age = EvaluatePerception("Probe_Age", owner)
    local all = FindPlanet.Get_All_Planets()
    Maximum = EvaluatePerception("Probe_MaxStarbase", owner, all[table.getn(all)])
end
)LUA";
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "timing_" + std::to_string(workers), timing, false, 4242, executor, players, [&] { return timed; });
        expect(number_global(run, "Age") == Number::from_repr(std::bit_cast<std::uint64_t>(1.5)) && integer_global(run, "Maximum") == 4,
            "story perception exposes the galactic clock and the target's current station cap");
    }

    // GOL-17: a story script's StructureCount, for itself and for the human, over built and queued structures.
    namespace ai = eawr::script::foc::ai;
    ai::GalacticPerceptionSetup general;
    general.players = {{1, 1, "Copper", "Normal", false, false, true, ids[0]}, {2, 2, "Indigo", "Normal", false, true, false, ids.back()}};
    gc::ProductionSetup built;
    gc::ObserverSetup observer;
    observer.players = {{1, true, false, 0, 0, {}, false}, {2, false, false, 0, 0, {}, false}};
    for (std::size_t index = 0; index < ids.size(); ++index) {
        const auto id = ids[index];
        const gc::PlayerId holder = index < 2 ? 1 : 2;
        general.planets.push_back({id, "PROBE_PLANET_" + std::to_string(index), 0, {}, {}, {}, {}, {}});
        gc::PlanetProduction row; row.planet = id; row.target_owner = holder; row.ground_slots = 5;
        if (index < 2) row.objects.push_back({70 + 2 * static_cast<eawr::sim::EntityId>(index), 500, 1, {},
            gc::ProductionDomain::ground, gc::ProductionKind::structure});
        if (index == 0) {
            row.objects.push_back({71, 500, 1, {}, gc::ProductionDomain::ground, gc::ProductionKind::structure});
            row.queues[0] = {{500, 1, 80, {}, {}, {}}};
        }
        built.planets.push_back(row);
        gc::ObserverPlanet seen; seen.planet = id; seen.allegiance = seen.target_owner = holder;
        observer.planets.push_back(seen);
    }
    general.markup_hints[1].set = "PROBE_HINTS";
    general.markup_hints[1].defaults = {{"CHOKEPOINT", ai::real(2)}, {"PRIORITYTARGET", ai::real(0)}};
    // Every planet: the script asks about the first planet of its own list, whichever that is.
    for (std::size_t index = 0; index < ids.size(); ++index)
        general.markup_hints[1].planets["PROBE_PLANET_" + std::to_string(index)] = {{"PRIORITYTARGET", ai::real(5)}};
    eawr::script::foc::AiType yard; yard.type_id = 500; yard.name = "PROBE_YARD";
    general.types.push_back(yard);
    const auto furnished = std::make_shared<gc::GalacticSnapshot>(90, clock,
        std::vector<gc::GalacticPlayer>(base->players().begin(), base->players().end()),
        std::vector<gc::Planet>(base->planets().begin(), base->planets().end()), std::vector<gc::Route>{},
        std::vector<gc::Fleet>{}, std::vector<gc::GalacticEvent>{}, std::nullopt, std::nullopt, nullptr,
        std::nullopt, std::vector<gc::Seat>{}, std::nullopt, built, std::nullopt,
        std::vector<gc::PoliticalControlEffect>{}, std::vector<gc::PopulationTotal>{}, observer);
    const std::string structures = R"LUA(
function main()
    local copper, indigo = Find_Player("Copper"), Find_Player("Indigo")
    local planet = FindPlanet.Get_All_Planets()[1]
    local function ask(name, who, at)
        local ok, value
        if at then ok, value = pcall(EvaluatePerception, name, who, at) else ok, value = pcall(EvaluatePerception, name, who) end
        if ok then return value end
        return -1
    end
    Own = ask("Probe_Yards", copper)
    OwnDone = ask("Probe_Yards_Done", copper)
    Human = ask("Probe_Human_Yards", indigo)
    Controlled = ask("Probe_Controlled", copper)
    Slots = ask("Probe_Slots", copper, planet)
    Converted = ask("Probe_Converted", copper, planet)
    Hint = ask("Probe_Hint", copper, planet)
    HintDefault = ask("Probe_Hint_Default", copper, planet)
    HintUnknown = ask("Probe_Hint_Unknown", copper, planet)
    HintNoMarkup = ask("Probe_Hint", indigo, planet)
end
)LUA";
    // The same world after a battle over the script's first planet and its conquest.
    const std::string ages = R"LUA(
function main()
    local copper, indigo = Find_Player("Copper"), Find_Player("Indigo")
    local fought, other = FindPlanet("Probe_Planet"), FindPlanet("Other_Planet")
    local function ask(name, who, at)
        local ok, value
        if at then ok, value = pcall(EvaluatePerception, name, who, at) else ok, value = pcall(EvaluatePerception, name, who) end
        if ok then return value end
        return -1
    end
    Converted = ask("Probe_Converted", copper, fought)
    OtherAsked = ask("Probe_Converted", indigo, fought)
    Fought = ask("Probe_Fought", indigo, fought)
    Landed = ask("Probe_Landed", indigo, fought)
    OtherConverted = ask("Probe_Converted", indigo, other)
    OtherFought = ask("Probe_Fought", indigo, other)
    Defended = ask("Probe_Defended", copper)
    Attacked = ask("Probe_Attacked", indigo)
    OtherDefended = ask("Probe_Defended", indigo)
    OtherAttacked = ask("Probe_Attacked", copper)
    HumanDefended = ask("Probe_Human_Defended", indigo)
    NoPlanet = ask("Probe_Fought", indigo)
end
)LUA";
    const auto fought = std::find_if(players.planets.begin(), players.planets.end(), [](const auto& row) { return row.first == "Probe_Planet"; });
    expect(fought != players.planets.end(), "the probe planet is in the campaign");
    gc::CampaignEventFrames frames;
    frames.planets.push_back({fought->second, 45, std::nullopt, 30});
    frames.players = {{1, 40, std::nullopt, std::nullopt, std::nullopt}, {2, std::nullopt, 40, std::nullopt, std::nullopt}};
    gc::SharedSnapshotSections sections; sections.event_frames = std::make_shared<const gc::CampaignEventFrames>(frames);
    const auto eventful = std::make_shared<gc::GalacticSnapshot>(90, clock,
        std::vector<gc::GalacticPlayer>(base->players().begin(), base->players().end()),
        std::vector<gc::Planet>(base->planets().begin(), base->planets().end()), std::vector<gc::Route>{},
        std::vector<gc::Fleet>{}, std::vector<gc::GalacticEvent>{}, std::nullopt, std::nullopt, nullptr,
        std::nullopt, std::vector<gc::Seat>{}, std::nullopt, built, std::nullopt,
        std::vector<gc::PoliticalControlEffect>{}, std::vector<gc::PopulationTotal>{}, observer,
        std::nullopt, std::nullopt, std::vector<gc::ObservedProductionOffer>{}, nullptr, std::nullopt, nullptr, std::nullopt, std::nullopt,
        std::nullopt, nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, sections);
    auto hosted = players;
    hosted.script_world = std::make_shared<const cpn::GalacticScriptWorld>(general);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "structures_" + std::to_string(workers), structures, false, 4242, executor, hosted, [&] { return furnished; });
        expect(integer_global(run, "Own") == 4 && integer_global(run, "OwnDone") == 3,
            "story Variable_Self.StructureCount adds queued structures unless complete-only is 1 (WGA-286/287)");
        expect(integer_global(run, "Human") == 4,
            "another player's story query counts the human's structures through Variable_Human (WGA-514)");
        expect(integer_global(run, "Controlled") == 2 && integer_global(run, "Slots") == 5,
            "story perception reads planets controlled and a planet's structure slots from the AI's code (GOL-17)");
        expect(integer_global(run, "Converted") == -1, "an age stays a script error where the galaxy names no event frames: unknown is not 'never' (GOL-17)");
        expect(integer_global(run, "Hint") == 5 && integer_global(run, "HintDefault") == 2,
            "story perception reads a planet's authored hint, else the hint set's default (WGA-428)");
        expect(integer_global(run, "HintUnknown") == -1 && integer_global(run, "HintNoMarkup") == -1,
            "a hint nothing names, or a player without markup, stays a script error (WGA-428)");
        // GGL-02, WGA-513/517/518: the galaxy's own frames answer the ages for every player, the human (Copper) too, without an AI.
        auto aged = run_scripted(root, "ages_" + std::to_string(workers), ages, false, 4242, executor, hosted, [&] { return eventful; });
        const auto rate = general.logical_fps;
        const auto never = ai::to_single(ai::real(1000000000000000000LL));
        expect(number_global(aged, "Converted") == ai::real(60) * ai::to_single(ai::real(1) / ai::real(rate))
            && number_global(aged, "OtherAsked") == number_global(aged, "Converted"),
            "story TimeSinceConversion is the time since the change of owner, the same for every player");
        expect(number_global(aged, "Fought") == ai::real(45) * ai::to_single(ai::real(1) / ai::real(rate)) && number_global(aged, "Landed") == never,
            "story TimeSinceSpaceConflict is the time since the battle ended; the ground battle never happened");
        expect(number_global(aged, "OtherConverted") == never && number_global(aged, "OtherFought") == never,
            "a planet without an event reads the very large value");
        const auto since = ai::real(50) / ai::real(rate);
        expect(number_global(aged, "Defended") == since && number_global(aged, "Attacked") == since, "each side of the last conflict reads when it began");
        expect(number_global(aged, "OtherDefended") == never && number_global(aged, "OtherAttacked") == never, "a side never taken reads the very large value");
        expect(number_global(aged, "HumanDefended") == since, "Variable_Human reads the human's own conflicts, whoever asks");
        expect(integer_global(aged, "NoPlanet") == -1, "a planet's age without a planet stays a script error");
        auto bare = run_scripted(root, "structures_bare_" + std::to_string(workers), structures, false, 4242, executor, players, [&] { return furnished; });
        expect(integer_global(bare, "Own") == -1, "without the script world the lookup is refused, not invented");
    }
}

// GOL-22: a story script's EvaluatePerception on equations with Script_<Module>.Evaluate lookups. Synthetic evaluators: one
// reads the player's objects and their combat ratings, one counts its own calls, one reads a GlobalValue the script just set,
// one asks a perception back, and the others fail.
void story_script_evaluators(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    namespace ai = eawr::script::foc::ai;
    gc::SyntheticGalaxyOptions shape; shape.players = 2; shape.planets = 4; shape.fleets_per_player = 2; shape.members_per_fleet = 3;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    std::int64_t members = 0;
    std::set<gc::TypeId> member_types;
    // The perception code reads each fleet's presence from its members' actor records.
    std::vector<gc::CensusObject> actors;
    for (const auto& fleet : base->fleets())
        for (const auto& member : fleet.members) {
            member_types.insert(member.type);
            if (fleet.owner == 1) ++members;
            gc::CensusObject row{}; row.id = member.id; row.original_type = row.current_type = member.type; row.owner = fleet.owner;
            row.planet = fleet.orbit; row.container = fleet.id; row.combat_role = gc::ActorCombatRole::ordinary;
            actors.push_back(row);
        }
    std::sort(actors.begin(), actors.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::move(actors));
    const std::shared_ptr<const gc::GalacticSnapshot> published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    expect(members > 0, "the fixture gives the asking player units");

    const auto data = root / "equations" / "loose";
    std::filesystem::remove_all(root / "equations");
    write(data / "xml" / "ai" / "perceptualequations" / "probe.xml", "<?xml version=\"1.0\" ?>\n<Equations>\n"
        "\t<Probe_Power>\n\t\tScript_ProbePower.Evaluate {Parameter_Script_String = \"Corvette\"}\n\t</Probe_Power>\n"
        "\t<Probe_Frigates>\n\t\tScript_ProbePower.Evaluate {Parameter_Script_String = \"Frigate\"}\n\t</Probe_Frigates>\n"
        "\t<Probe_Twice>\n\t\tFunction_Probe_Power.Evaluate * 2\n\t</Probe_Twice>\n"
        "\t<Probe_Calls>\n\t\tScript_ProbeCalls.Evaluate\n\t</Probe_Calls>\n"
        "\t<Probe_Stored>\n\t\tScript_ProbeStored.Evaluate\n\t</Probe_Stored>\n"
        "\t<Probe_Network>\n\t\tScript_ProbeNetwork.Evaluate\n\t</Probe_Network>\n"
        "\t<Probe_Back>\n\t\tScript_ProbeBack.Evaluate\n\t</Probe_Back>\n"
        "\t<Probe_Faction>\n\t\tVariable_Self.IsFaction {Parameter_Faction = \"Copper\"}\n\t</Probe_Faction>\n"
        "\t<Probe_Boom>\n\t\tScript_ProbeBoom.Evaluate\n\t</Probe_Boom>\n"
        "\t<Probe_Spin>\n\t\tScript_ProbeSpin.Evaluate\n\t</Probe_Spin>\n"
        "\t<Probe_Text>\n\t\tScript_ProbeText.Evaluate\n\t</Probe_Text>\n"
        "\t<Probe_Absent>\n\t\tScript_NoSuchModule.Evaluate\n\t</Probe_Absent>\n</Equations>\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-evaluator-equations"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));

    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.perception = take(cpn::GalacticObjectPerception::load(files));
    ai::GalacticPerceptionSetup general;
    std::vector<gc::PlanetId> ids;
    for (const auto& row : published->planets()) ids.push_back(row.id);
    general.players = {{1, 1, "COPPER", "NORMAL", false, false, true, ids.front()}, {2, 2, "INDIGO", "NORMAL", false, true, false, ids.back()}};
    for (std::size_t index = 0; index < ids.size(); ++index)
        general.planets.push_back({ids[index], "PROBE_PLANET_" + std::to_string(index), 0, {}, {}, {}, {}, {}});
    eawr::script::foc::AiContent content;
    content.categories = {{"CORVETTE", 4}, {"FRIGATE", 8}};
    for (const auto type : member_types) {
        eawr::script::foc::AiType ship;
        ship.type_id = type; ship.name = "PROBE_SHIP_" + std::to_string(type); ship.category_bits = 4; ship.combat_power = ai::real(10);
        content.types.push_back(ship);
    }
    std::map<std::string, std::string> modules;
    const auto module = [&](const std::string& name, const std::string& text) {
        modules.emplace("data/scripts/evaluators/" + name + ".lua", text);
    };
    module("probepower",
        "function Evaluator_Clean_Up() end\n"
        "function Evaluate(categories)\n"
        "  local sum = 0\n"
        "  for _, unit in pairs(Find_All_Objects_Of_Type(PlayerObject, categories)) do sum = sum + unit.Get_Type().Get_Combat_Rating() end\n"
        "  return sum\n"
        "end\n");
    module("probecalls", "function Evaluate() Calls = (Calls or 0) + 1 return Calls end\n");
    module("probestored", "function Evaluate() return GlobalValue.Get(\"PROBE_KEY\") or -5 end\n");
    module("probeback", "function Evaluate() return EvaluatePerception(\"Probe_Faction\", PlayerObject) * 10 end\n");
    module("probenetwork", "function Evaluate() if Is_Multiplayer_Mode() then return 1 end return 0 end\n"); // #11879
    module("probeboom", "function Evaluate() error(\"probe failure\") end\n");
    module("probespin", "function Evaluate() while true do end end\n");
    module("probetext", "function Evaluate() return \"none\" end\n");
    const std::string body = R"LUA(
function main()
    local owner = Find_Player("Copper")
    Why = ""
    local function ask(name)
        local ok, value = pcall(EvaluatePerception, name, owner)
        if ok then return value end
        Why = Why .. tostring(value) .. ";"
        return -1
    end
    Round = 0
    while true do
        Round = Round + 1
        Why = ""
        Power = ask("Probe_Power")
        Frigates = ask("Probe_Frigates")
        Twice = ask("Probe_Twice")
        Calls = ask("Probe_Calls")
        GlobalValue.Set("PROBE_KEY", 40 + Round)
        Stored = ask("Probe_Stored")
        Network = ask("Probe_Network")
        Back = ask("Probe_Back")
        Boom = ask("Probe_Boom")
        Spin = ask("Probe_Spin")
        Text = ask("Probe_Text")
        Absent = ask("Probe_Absent")
        Again = ask("Probe_Power")
        coroutine.yield(true)
    end
end
)LUA";
    const auto why_of = [](Scripted& run) {
        const auto value = take(run.scripts.read_global(run.instance, "Why"));
        const auto* text = value ? std::get_if<std::string>(&value->data) : nullptr;
        return text ? *text : std::string{};
    };
    const auto host = [&](bool with_evaluators, bool network = false) {
        auto hosted = players;
        auto script_world = std::make_shared<const cpn::GalacticScriptWorld>(general);
        if (with_evaluators) script_world->use_evaluators(content, modules, network);
        hosted.script_world = std::move(script_world);
        return hosted;
    };
    {
        auto run = run_scripted(root, "evaluators_unmounted", body, false, 4242, eawr::sim::InlineExecutor{}, host(false),
            [&] { return published; });
        expect(integer_global(run, "Power") == -1
                && why_of(run).find("lookup SCRIPT_PROBEPOWER.EVALUATE is not available to scripts") != std::string::npos,
            "without the mounted evaluator scripts the lookup is refused, not invented (said: " + why_of(run) + ")");
    }
    for (const bool network : {false, true}) {
        auto run = run_scripted(root, network ? "evaluators_network" : "evaluators_local", body, false, 4242, eawr::sim::InlineExecutor{},
            host(true, network), [&] { return published; });
        expect(integer_global(run, "Network") == (network ? 1 : 0),
            "#11879: an evaluator script is told whether the campaign is a network match (said: " + why_of(run) + ")");
    }
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto running = host(true);
        auto run = run_scripted(root, "evaluators_" + std::to_string(workers), body, false, 4242, executor, running,
            [&] { return published; });
        const auto check = [&](Scripted& at, std::int64_t round, const std::string& when) {
            const auto said = why_of(at);
            expect(integer_global(at, "Power") == members * 10 && integer_global(at, "Frigates") == 0
                    && integer_global(at, "Twice") == members * 20 && integer_global(at, "Again") == members * 10,
                when + ": a story script's perception runs the mounted evaluator over the player's objects (GOL-22; said: " + said + ")");
            expect(integer_global(at, "Calls") == 1, when + ": every call starts from freshly loaded evaluator scripts (GOL-22)");
            expect(integer_global(at, "Stored") == 40 + round,
                when + ": an evaluator reads the GlobalValue the calling script just set (GOL-22, L-55)");
            expect(integer_global(at, "Back") == 10, when + ": an evaluator asks a perception back (GOL-22; said: " + said + ")");
            expect(integer_global(at, "Boom") == -1 && integer_global(at, "Spin") == -1 && integer_global(at, "Text") == -1
                    && integer_global(at, "Absent") == -1 && said.find("probe failure") != std::string::npos
                    && said.find("no evaluator module NOSUCHMODULE") != std::string::npos,
                when + ": a failing, endless, non-numeric or missing evaluator is the calling script's error (GOL-22; said: " + said + ")");
        };
        check(run, 1, "first service");
        auth::ServiceOptions options; options.time_tick = 2;
        take(run.scripts.service(executor, options));
        const auto saved = take(run.scripts.save());
        // The loaded campaign has a script world of its own: nothing of an evaluator is carried over, and nothing is missed.
        const auto loaded = host(true);
        auto restored = Scripted{run.content, run.subs,
            take(cpn::create_galactic_story_scheduler(*run.content, story_config(4242), false, loaded, [&] { return published; })),
            {}, run.instance};
        take(restored.scripts.load(saved));
        options.time_tick = 3;
        take(run.scripts.service(executor, options));
        take(restored.scripts.service(executor, options));
        check(run, 3, "without a reload");
        check(restored, 3, "after save and reload");
        const auto hash = take(run.scripts.state_hash());
        expect(take(restored.scripts.state_hash()) == hash, "the reloaded story scripts continue identically");
        if (reference.empty()) reference = hash;
        expect(hash == reference, "evaluator answers agree across worker counts");
    }
}

// #7132 (legacy #6825, #7066, #6826): Create_Thread.Is_Thread_Active (L-50) and Assemble_Fleet (WST-98).
void thread_and_fleet_assembly(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    // One player, two planets, three fleets of two members: fleets 0 and 2 orbit one planet, fleet 1 the other.
    gc::SyntheticGalaxyOptions shape; shape.players = 1; shape.planets = 2; shape.fleets_per_player = 3; shape.members_per_fleet = 2;
    auto world = take(gc::GalacticSession::create(gc::synthetic_galaxy(shape)));
    const auto base = world.snapshot();
    const std::vector<gc::Fleet> fleets(base->fleets().begin(), base->fleets().end());
    expect(fleets.size() == 3 && fleets[0].orbit == fleets[2].orbit && fleets[0].orbit != fleets[1].orbit,
        "the fixture galaxy has two fleets at one planet and one at another");
    const auto actor_of = [&](const gc::Fleet& fleet, std::size_t member, gc::TypeId type) {
        gc::CensusObject row{}; row.id = fleet.members.at(member).id; row.original_type = row.current_type = type; row.owner = 1;
        row.planet = fleet.orbit; row.container = fleet.id;
        return row;
    };
    gc::CensusObject landed{}; landed.id = 900; landed.original_type = landed.current_type = 75; landed.owner = 1; landed.planet = fleets[0].orbit;
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector<gc::CensusObject>{
        actor_of(fleets[0], 0, 71), actor_of(fleets[0], 1, 72), actor_of(fleets[1], 0, 73), actor_of(fleets[2], 0, 74), landed});
    const std::shared_ptr<const gc::GalacticSnapshot> published = gc::GalacticSnapshot::native_view(base, std::move(changes));
    cpn::GalacticStoryPlayers players{};
    players.factions = {"Copper"};
    players.players = {{1, "Copper", "Normal"}};
    players.types = {{"Unit_A1", 71}, {"Unit_A2", 72}, {"Unit_B1", 73}, {"Unit_C1", 74}, {"Unit_L", 75}};
    players.planets = {{"Planet_Probe", fleets[0].orbit}};
    const std::string body = R"LUA(
function Worker() end
function main()
    local id = Create_Thread("Worker")
    SlotId = id
    IsActive = Create_Thread.Is_Thread_Active(id)
    BeyondActive = Create_Thread.Is_Thread_Active(id + 50)
    NegativeActive = Create_Thread.Is_Thread_Active(-1)
    Create_Thread.Kill(id)
    EndedActive = Create_Thread.Is_Thread_Active(id)
    BadTypeFails = not pcall(Create_Thread.Is_Thread_Active, "x")
    BadCountFails = not pcall(Create_Thread.Is_Thread_Active, 1, 2)
    Done = true
end
)LUA";
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "assemble_" + std::to_string(workers), body, false, 4242, executor, players, [&] { return published; });
        expect(run.first.diagnostics.empty() && flag_global(run, "Done"), "the thread and fleet script runs to its end without a diagnostic");
        expect(flag_global(run, "IsActive") && !flag_global(run, "BeyondActive") && !flag_global(run, "NegativeActive")
            && flag_global(run, "EndedActive") && flag_global(run, "BadTypeFails") && flag_global(run, "BadCountFails"),
            "Is_Thread_Active is false below zero and at or beyond the slots ever created, true in range even after the thread ended (L-50)");
        int bad_case = 0;
        for (const char* call : {"Assemble_Fleet(a1)", "Assemble_Fleet({})", "Assemble_Fleet({a1}, {a2})"}) {
            expect(ends_after_its_pass(run_scripted(root, "assemble_error_" + std::to_string(bad_case++) + "_" + std::to_string(workers),
                       script_error_pass("    local a1 = Find_First_Object(\"Unit_A1\")\n    local a2 = Find_First_Object(\"Unit_A2\")", call),
                       false, 4242, executor, players, [&] { return published; })),
                std::string(call) + ": a non-table, an empty table and a wrong parameter count are script errors that end the script (L-61)");
        }
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "thread and fleet answers agree across worker counts");
    }
    // The assembly itself is the story batch's (galactic.assemble_fleet), so units spawned earlier in the step take part.
    auto log = std::make_shared<SpawnLog>();
    auto spawned = run_spawn(root, "assemble_batch", R"LUA(
function main()
    local player = Find_Player("Copper")
    local first = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), player)
    local second = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), player)
    Answer = Assemble_Fleet({first[1], second[1]})
    Done = true
end
)LUA", log);
    expect(spawned.first.diagnostics.empty() && flag_global(spawned, "Done")
        && log->actions.size() == 3 && log->actions.back() == "galactic.assemble_fleet:[1/500,1/501,]",
        "Assemble_Fleet hands its list, same-step spawns included, to the story batch");
    // A story naming Assemble_Fleet asks for the ordered native service.
    const auto data = root / "assemble_scope" / "loose";
    std::filesystem::remove_all(root / "assemble_scope");
    write(data / "scripts" / "story" / "Assemble_Script.lua", "function main() Assemble_Fleet({}) end");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-assemble-scope"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<st::SubPlotDef> plots{sub("A.xml", "Assemble_Script", {})};
    expect(take(cpn::GalacticStoryScripts::load(files, plots))->uses_immediate_effects(),
        "a story naming Assemble_Fleet asks for the ordered native service");
}

// #7132: Player.Give_Money and a game object's Despawn reach the ordered immediate effects, like Spawn_Unit and Prevent_AI_Usage.
void story_money_and_despawn(const std::filesystem::path& root) {
    const std::string body = R"LUA(
function main()
    local player = Find_Player("Copper")
    player.Give_Money(250)
    player.Give_Money(-50)
    local list = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), player)
    list[1].Despawn()
    Done = true
end
)LUA";
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto log = std::make_shared<SpawnLog>();
        auto run = run_spawn(root, "money_" + std::to_string(workers), body, log, executor);
        expect(run.first.diagnostics.empty() && flag_global(run, "Done"), "Give_Money and Despawn raise no diagnostic");
        expect(log->actions == (std::vector<std::string>{"galactic.give_money:2/1", "galactic.give_money:2/1",
            "galactic.spawn_unit:2/1:1/9:3/70", "galactic.object_despawn:1/500"}),
            "Give_Money names the player and Despawn the object, in script order, through the immediate effects");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "Give_Money and Despawn scripts agree across worker counts");
    }
    // #9552: the original applies an engine call when it is made, so a Lua error later in the same resume leaves the
    // earlier calls applied (retail Lua console check: Give_Money then error() kept the credits, Despawn then error()
    // kept the removal). Only the failing call itself, here a Give_Money with a bad argument, stages nothing.
    std::string kept_reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto log = std::make_shared<SpawnLog>();
        auto run = run_spawn(root, "money_error_" + std::to_string(workers), R"LUA(
function main()
    local player = Find_Player("Copper")
    player.Give_Money(250)
    local list = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), player)
    list[1].Despawn()
    player.Give_Money("five")
    Done = true
end
)LUA", log, executor);
        expect(!run.first.diagnostics.empty() && !flag_global(run, "Done"), "the bad Give_Money ends the resume with a diagnostic");
        expect(log->actions == (std::vector<std::string>{"galactic.give_money:2/1", "galactic.spawn_unit:2/1:1/9:3/70",
            "galactic.object_despawn:1/500"}),
            "calls made before the error stay applied, in script order; the failing call stages nothing");
        const auto hash = take(run.scripts.state_hash());
        if (kept_reference.empty()) kept_reference = hash;
        expect(hash == kept_reference, "an error after engine calls agrees across worker counts");
    }
    // Bad arguments are named faults of that thread and ask the world for nothing.
    auto bad_log = std::make_shared<SpawnLog>();
    auto bad = run_spawn(root, "money_bad", R"LUA(
function F1() Find_Player("Copper").Give_Money() end
function F2() Find_Player("Copper").Give_Money("five") end
function F3() Find_Player("Copper").Give_Money(1, 2) end
function F4() FindPlanet("Planet_Probe").Despawn(1) end
function main()
    for i = 1, 4 do Create_Thread("F" .. i) end
    coroutine.yield(true)
    Alive = true
end
)LUA", bad_log);
    std::size_t named{};
    for (const auto& row : bad.first.diagnostics)
        if (row.message.find("Give_Money requires") != std::string::npos || row.message.find("Despawn requires") != std::string::npos) ++named;
    expect(named == 4 && bad_log->actions.empty(), "each bad Give_Money or Despawn call is a named fault and stages nothing");
    // The story scripts' world host gets the removal verb the object scripts' host has (the AI runtime adds it for a story that asks for immediate effects).
    cpn::GalacticWorldImmediateRules rules;
    cpn::add_galactic_despawn_rule(rules);
    expect(rules.verbs.contains("galactic.object_despawn"), "the despawn rule adds the script removal verb to a world host's rules");
    // A story naming Give_Money asks for the ordered native service (the scan has no other way to know a script needs it).
    const auto data = root / "money_scope" / "loose";
    std::filesystem::remove_all(root / "money_scope");
    write(data / "scripts" / "story" / "Rand_Script.lua", "function main() Find_Player('Copper').Give_Money(5) end");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-money-scope"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<st::SubPlotDef> plots{sub("R.xml", "Rand_Script", {})};
    expect(take(cpn::GalacticStoryScripts::load(files, plots))->uses_immediate_effects(),
        "a story naming Give_Money asks for the ordered native service");
}
// WST-57: a story script's fleet Move_To answers a block whose IsFinished is serviced by the world on every call and whose Result
// is the fleet; the block's warnings and Invade's are the script's warnings, with planet names; Invade takes no argument.
void story_fleet_moves(const std::filesystem::path& root) {
    const std::string body = R"LUA(
function main()
    local fleet = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))[1]
    local block = fleet.Move_To(FindPlanet("Planet_Probe"))
    Polls = 0
    while not block.IsFinished() do Polls = Polls + 1 end
    SameFleet = block.Result() == fleet
    fleet.Invade()
    Done = true
end
)LUA";
    auto log = std::make_shared<SpawnLog>(); log->move_polls = 3;
    auto run = run_spawn(root, "moves", body, log);
    expect(run.first.diagnostics.empty() && flag_global(run, "Done") && integer_global(run, "Polls") == 3 && flag_global(run, "SameFleet"),
        "Move_To's block polls the world until it finishes and answers the fleet");
    expect(ends_after_its_pass(run_spawn(root, "invade_count", script_error_pass(
               "    local fleet = Spawn_Unit(Find_Object_Type(\"Hero_Probe\"), FindPlanet(\"Planet_Probe\"), Find_Player(\"Copper\"))[1]",
               "fleet.Invade(1)"), std::make_shared<SpawnLog>())),
        "Invade takes no argument: a script error that ends the script (L-61)");
    expect(log->actions == (std::vector<std::string>{"galactic.spawn_unit:2/1:1/9:3/70", "galactic.story_move:1/500:1/9",
        "galactic.story_move_poll:22/500", "galactic.story_move_poll:22/500", "galactic.story_move_poll:22/500",
        "galactic.story_move_poll:22/500", "galactic.story_invade:1/500"}),
        "Move_To names the fleet and the planet, each IsFinished services the block, Invade names the fleet");
    auto warned_log = std::make_shared<SpawnLog>(); warned_log->move_no_path = true; warned_log->invade_warning = true;
    auto warned = run_spawn(root, "moves_warned", body, warned_log);
    std::size_t path_warning{}, invade_warning{};
    for (const auto& row : warned.first.diagnostics) {
        if (row.code != auth::codes::script_warning) continue;
        if (row.message.find("Move_To -- Unable to find a path from Planet_Probe to Planet_Probe.") != std::string::npos) ++path_warning;
        if (row.message.find("Invade -- this fleet is not at a planet.") != std::string::npos) ++invade_warning;
    }
    expect(flag_global(warned, "Done") && path_warning == 1 && invade_warning == 1 && count_code(warned.first, auth::codes::script_error) == 0,
        "a block's warning names its planets, Invade's warning is the script's, and neither stops the script");
}
// WST-55/57 (#12727): in the original a Story_Event, a plot edit and an Invade each act inside their call. So the commit runs them in
// the script's order: an event before an Invade reaches the plots before the landing does, one after it later.
struct ScriptOrderLog final : cpn::GalacticStorySink {
    explicit ScriptOrderLog(std::vector<std::string>& out) : told(&out) {}
    eawr::core::Result<void> plot(const st::PlotCommand& command) override {
        told->push_back("edit " + (command.values.empty() ? std::string{} : command.values.front()));
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<void> notify(const st::TextNotice& notice) override {
        told->push_back("event " + notice.text);
        return eawr::core::Result<void>::success();
    }
    void clear_flag(st::Player, std::uint64_t, std::string_view) override {}
    bool flag(st::Player, std::uint64_t, std::string_view) const override { return false; }
    std::vector<std::string>* told;
};
void invade_keeps_the_script_order(const std::filesystem::path& root) {
    const std::string body = R"LUA(
function main()
    local planet = FindPlanet("Planet_Probe")
    local fleet = Spawn_Unit(Find_Object_Type("Hero_Probe"), planet, Find_Player("Copper"))[1]
    Story_Event("Arm")
    fleet.Invade()
    Story_Event("Late")
    Get_Story_Plot("Edited.xml").Get_Event("Travel").Set_Event_Parameter(0, planet)
    fleet.Invade()
    Done = true
end
)LUA";
    const std::vector<std::string> in_order{"event Arm", "invade 9 21 31", "event Late", "edit PLANET_PROBE", "invade 9 21 31"};
    std::vector<std::string> told;
    const auto make_link = [&] {
        auto link = std::make_shared<cpn::GalacticStoryLink>();
        link->bind(std::vector<st::SubPlotDef>{sub("Edited.xml", "", {start_event("Travel")})}, std::make_unique<ScriptOrderLog>(told));
        return link;
    };
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        told.clear();
        const auto link = make_link();
        link->set_invasion([&](const auto planet, const auto transports) {
            std::string row = "invade " + std::to_string(planet);
            for (const auto id : transports) row += " " + std::to_string(id);
            told.push_back(std::move(row));
            return eawr::core::Result<bool>::success(true);
        });
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_spawn(root, "invade_order_" + std::to_string(workers), body, std::make_shared<SpawnLog>(), executor, {}, {}, link);
        expect(run.first.diagnostics.empty() && flag_global(run, "Done") && told.empty(), "nothing lands and no event is told before the commit");
        take(link->commit(run.first));
        if (told != in_order) for (const auto& row : told) std::cerr << "script order: " << row << '\n';
        expect(told == in_order, "the events, the plot edit and the landings act in the script's order");
        expect(std::none_of(run.first.commands.begin(), run.first.commands.end(),
            [](const auto& command) { return command.verb == cpn::verb_story_invade; }), "a landing order is never left to be routed as a seat order");
    }
    told.clear();
    const auto failing = make_link();
    failing->set_invasion([](auto, auto) {
        eawr::core::Diagnostic error; error.code = "EAWR-SIM-0501"; error.message = "the landing failed";
        return eawr::core::Result<bool>::failure(std::move(error));
    });
    auto failed = run_spawn(root, "invade_order_failed", body, std::make_shared<SpawnLog>(), eawr::sim::InlineExecutor{}, {}, {}, failing);
    const auto refused = failing->commit(failed.first);
    expect(!refused && refused.error().message == "the landing failed", "a landing that fails ends the step");
    const auto unbound = make_link();
    auto noted = run_spawn(root, "invade_order_unbound", body, std::make_shared<SpawnLog>(), eawr::sim::InlineExecutor{}, {}, {}, unbound);
    take(unbound->commit(noted.first));
    expect(std::count_if(noted.first.load_notes.begin(), noted.first.load_notes.end(),
        [](const auto& row) { return row.object == "Invade"; }) == 2, "without a landing owner each order leaves a note");
}
// WST-133: FindTarget.Reachable_Target for a story script, over a hand-built galaxy of nine planets: 1 is the searcher's, 2, 3
// and 6..9 the enemy's, 4 a neutral's and 5 an ally's. 6 is restricted for the AI, 7 not revealed, 8 hidden but revealing itself,
// 9 out of reach of every other planet. Routes join neighbours: 1-2, 2-3 and 1-8; planet 2 has an enemy starbase.
struct TargetGalaxy {
    std::shared_ptr<const eawr::sim::galactic::GalacticSnapshot> snapshot;
    cpn::GalacticStoryPlayers players;
};
TargetGalaxy target_galaxy(const std::filesystem::path& root, eawr::sim::galactic::PlanetId restricted = 6, bool with_height = false) {
    namespace gc = eawr::sim::galactic;
    namespace ai = eawr::script::foc::ai;
    using Number = eawr::script::numeric::LuaNumber;
    const auto f = [](std::int64_t value) { return take(eawr::sim::math::Fixed::from_integer(value)); };
    std::vector<gc::Planet> planets;
    const std::array<std::pair<std::int64_t, std::int64_t>, 9> at{{{0, 0}, {100, 0}, {200, 0}, {-100, 0}, {0, 100}, {0, 200}, {0, 300}, {0, -100}, {5000, 0}}};
    const std::array<gc::PlayerId, 9> owners{1, 2, 2, 3, 4, 2, 2, 2, 2};
    const std::array<double, 9> values{0.5, 0.25, 0.75, 0.5, 1.0, 0.9375, 0.875, 0.125, 0.0625};
    TargetGalaxy out;
    auto& players = out.players;
    players.factions = {"Copper", "Indigo", "Slate", "Amber"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}, {3, "Slate", "Normal"}, {4, "Amber", "Normal"}};
    players.players[0].ai = players.players[2].ai = players.players[3].ai = true;
    players.players[1].human = true;
    players.players[2].neutral = true;
    ai::GalacticPerceptionSetup general;
    general.players = {{1, 1, "Copper", "Normal", false, true, false, 1}, {2, 2, "Indigo", "Normal", false, false, true, 2},
        {3, 3, "Slate", "Normal", true, true, false, 4}, {4, 4, "Amber", "Normal", false, true, false, 5}};
    general.enemy_relations.emplace();
    for (gc::PlayerId player = 1; player <= 4; ++player) for (gc::PlayerId other = 1; other <= 4; ++other)
        general.enemy_relations->push_back({player, other, (player == 2) != (other == 2) && player != 3 && other != 3});
    ai::GalacticForceType station; station.type = 80; station.power = Number(125); general.force_types.push_back(station);
    gc::ProductionSetup production;
    gc::ObserverSetup observer;
    observer.solo_reference_human = 2;
    observer.players = {{1, true, false, 0, 0, {4}, false}, {2, false, false, 0, 0, {}, false}, {3, true, false, 0, 0, {}, false}, {4, true, false, 0, 0, {1}, false}};
    gc::PoliticalControlSetup control;
    for (gc::PlayerId player = 1; player <= 4; ++player) for (gc::PlayerId other = 1; other <= 4; ++other)
        control.relations.push_back({player, other, player == other || (player + other == 5U && (player == 1 || player == 4))});
    auto access = std::make_shared<gc::PlanetAccessState>();
    for (std::size_t index = 0; index < at.size(); ++index) {
        const gc::PlanetId id = index + 1;
        planets.push_back({id, {f(at[index].first), f(at[index].second), f(0)}, owners[index]});
        if (with_height) {
            // Probe_Ship orbits planet 2 directly below the preferred enemy target, planet 3.
            if (id == 3) planets.back().position = {f(100), f(0), f(80)};
            if (id == 4) planets.back().position = {f(508), f(0), f(80)};
        }
        players.planets.push_back({"Planet_" + std::to_string(id), id});
        players.planet_types.emplace(id, std::pair<std::string, gc::TypeId>{"Planet_" + std::to_string(id), 90 + id});
        players.planet_base_income.emplace(id, Number::from_repr(std::bit_cast<std::uint64_t>(values[index])));
        players.route_z_adjust.emplace(id, Number(0));
        general.planets.push_back({id, "PLANET_" + std::to_string(id), 0, {}, {}, {}, {}, {}});
        gc::PlanetProduction row; row.planet = id; row.target_owner = owners[index];
        if (id == 2) { row.starbase_type = 80; row.starbase_owner = 2; }
        production.planets.push_back(row);
        gc::ObserverPlanet seen; seen.planet = id; seen.allegiance = seen.target_owner = owners[index];
        seen.automatic_reveal = id == 8;
        observer.planets.push_back(seen);
        for (gc::PlayerId player = 1; player <= 4; ++player) {
            gc::ObserverRecord record; record.player = player; record.planet = id; record.discovered = player != 2 || (id != 7 && id != 8);
            observer.records.push_back(record);
        }
        access->planets.push_back({id, id == restricted, std::nullopt});
    }
    std::sort(observer.records.begin(), observer.records.end(), [](const auto& a, const auto& b) { return std::pair{a.player, a.planet} < std::pair{b.player, b.planet}; });
    players.types = {{"Probe_Ship", 70}, {"Drifting_Ship", 71}, {"Lost_Ship", 72}};
    players.type_combat_ratings = {{70, Number(10)}, {80, Number(125)}};
    players.maximum_fleet_distance = Number(110);
    players.threat_tolerances = {Number(0), Number(50000), Number(7000000)};
    const auto data = root / "target_equations" / "loose";
    std::filesystem::remove_all(root / "target_equations");
    write(data / "xml" / "ai" / "perceptualequations" / "targets.xml", "<?xml version=\"1.0\" ?>\n<Equations>\n"
        "\t<Worth>\n\t\tVariable_Target.BaseIncome\n\t</Worth>\n"
        "\t<Worthless>\n\t\tVariable_Target.BaseIncome * 0\n\t</Worthless>\n</Equations>\n");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-target-equations"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    players.perception = take(cpn::GalacticObjectPerception::load(files));
    players.script_world = std::make_shared<const cpn::GalacticScriptWorld>(general);
    const std::vector<gc::GalacticPlayer> roster{{1, 1}, {2, 2}, {3, 3}, {4, 4}};
    const auto base = std::make_shared<const gc::GalacticSnapshot>(0, gc::GalacticClock{}, roster, planets, std::vector<gc::Route>{},
        std::vector<gc::Fleet>{}, std::vector<gc::GalacticEvent>{}, std::nullopt, std::nullopt, nullptr, std::nullopt, std::vector<gc::Seat>{},
        std::nullopt, production, control, std::vector<gc::PoliticalControlEffect>{}, std::vector<gc::PopulationTotal>{}, observer, std::nullopt,
        std::nullopt, std::vector<gc::ObservedProductionOffer>{}, std::shared_ptr<const std::vector<gc::ObservedPlanet>>{}, std::nullopt,
        std::shared_ptr<const std::vector<gc::CensusObject>>{}, std::nullopt, std::nullopt, std::nullopt, access);
    const auto actor = [](std::uint64_t id, gc::TypeId type, gc::PlanetId planet) {
        gc::CensusObject row{}; row.id = id; row.original_type = row.current_type = type; row.owner = 2; row.planet = planet; return row;
    };
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector<gc::CensusObject>{actor(40, 70, 2), actor(41, 71, 0)});
    out.snapshot = gc::GalacticSnapshot::native_view(base, std::move(changes));
    return out;
}
constexpr std::string_view target_helpers = R"LUA(
function Best(...)
    local target = FindTarget.Reachable_Target(unpack(arg))
    if not target then return 0 end
    -- Planet_1 is the oldest planet, and the list answers the newest first (GA-08).
    local planets = FindPlanet.Get_All_Planets()
    for i, planet in pairs(planets) do if target.Get_Game_Object() == planet then return table.getn(planets) + 1 - i end end
    return -1
end
)LUA";
void story_orbit_distance(const std::filesystem::path& root) {
    namespace gc = eawr::sim::galactic;
    const auto f = [](int n) { return take(Fixed::from_integer(n)); };
    gc::GalacticSetup s;
    s.players = {{1, 1, 0}, {2, 2, 0}};
    s.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    s.planets = {{1, {f(30), {}, {}}, 1}, {2, {f(48), f(10), {}}, 2}};
    s.rules.maximum_fleet_movement_distance = f(30);
    s.fleet_control.emplace();
    s.fleet_control->types = {{1, false, true, false}};
    s.fleet_control->detached_units = {{{10, 1}, 1, 1}};
    auto& m = s.movement.emplace();
    m.mode_modifier = f(1);
    m.types = {{1, f(2), f(100), 0, true, false, false, false}};
    m.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}};
    m.planets = {{1, f(1), false}, {2, f(1), false}};
    for (const auto& p : s.players) for (const auto& q : s.planets) m.access.push_back({p.player_id, q.id, true, false});
    auto world = take(gc::GalacticSession::create(s));
    const auto id = world.next_entity_id();
    take(world.submit({{0, {1}, 1}, gc::CreateFleet{1, {10}, 1}}));
    const auto tick = take(world.step(eawr::sim::InlineExecutor{}));
    // Give the synthetic shell a searchable type. The fleet and its motion come from the live command.
    gc::CensusObject shell;
    shell.id = id; shell.owner = 1; shell.planet = 1; shell.original_type = shell.current_type = 70;
    gc::NativeSnapshotChanges changes;
    changes.actors = std::make_shared<const std::vector<gc::CensusObject>>(std::vector{shell});
    const auto view = gc::GalacticSnapshot::native_view(tick.snapshot, std::move(changes));
    cpn::GalacticStoryPlayers players;
    players.factions = {"Copper", "Indigo"};
    players.players = {{1, "Copper", "Normal"}, {2, "Indigo", "Normal"}};
    players.types = {{"Probe_Fleet", 70}};
    players.planets = {{"Home", 1}, {"Marker", 2}};
    auto run = run_scripted(root, "orbit_distance", R"LUA(
function main()
    local fleet = Find_First_Object("Probe_Fleet")
    AtMarker = fleet.Get_Distance(FindPlanet("Marker")) == 0 and fleet.Get_Distance(FindPlanet("Home")) > 0
end
)LUA", false, 4242, eawr::sim::InlineExecutor{}, players, [&] { return view; });
    expect(flag_global(run, "AtMarker"), "story distance reads the new fleet at the offset from its planet");
}

void story_find_target(const std::filesystem::path& root) {
    {
        const auto raised = target_galaxy(root / "height", 6, true);
        const eawr::platform::ThreadWorkerAdapter executor(1);
        auto run = run_scripted(root, "target_height", R"LUA(
function main()
    local ship = Find_First_Object("Probe_Ship")
    local target = FindTarget.Reachable_Target(Find_Player("Copper"), "Worth", "Enemy", "Any", 1)
    Vertical = ship.Get_Distance(FindPlanet("Planet_3"))
    ToTarget = ship.Get_Distance(target)
    Diagonal = ship.Get_Distance(FindPlanet("Planet_4"))
end
)LUA", false, 4242, executor, raised.players, [&] { return raised.snapshot; });
        for (const auto& row : run.first.diagnostics) expect(false, "Galactic Get_Distance: " + row.message);
        expect(number_global(run, "Vertical") == 80, "Galactic Get_Distance includes height between a ship and a planet");
        expect(number_global(run, "ToTarget") == 80, "Galactic Get_Distance uses the AI target planet's height");
        const auto diagonal = number_global(run, "Diagonal");
        expect(diagonal && *diagonal * 1000 > 415768 && *diagonal * 1000 < 415770,
            "Galactic Get_Distance for 408 across and 80 below rounds to 416");
    }
    const auto galaxy = target_galaxy(root);
    const std::string body = std::string(target_helpers) + R"LUA(
function main()
    local copper, all = Find_Player("Copper"), "Enemy | Friendly | Neutral"
    local home, second = FindPlanet("Planet_1"), FindPlanet("Planet_2")
    local ship, drifting = Find_First_Object("Probe_Ship"), Find_First_Object("Drifting_Ship")
    local target = FindTarget.Reachable_Target(copper, "Worth", "Enemy", "Any", 1.0, home)
    Kept = target
    Valid = target.Is_Valid()
    NotPlanet = target ~= FindPlanet("Planet_3") and target.Get_Game_Object() == FindPlanet("Planet_3")
    SameTarget = target == FindTarget.Reachable_Target(copper, "worth", " enemy ", " any ")
    Enemy = Best(copper, "Worth", "Enemy", "Any")
    Friendly = Best(copper, "Worth", "Friendly", "Any")
    Neutral = Best(copper, "Worth", "Neutral", "Any")
    All = Best(copper, "Worth", all, "Any", 1)
    AllyFriendly = Best(Find_Player("Amber"), "Worth", "Friendly", "Any")
    BattleFlag = Best(copper, "Worth", "Enemy_Unit", "Any")
    Zero = Best(copper, "Worthless", "Enemy", "Any")
    Undefended = Best(copper, "Worth", "Enemy", "Enemy_Undefended", 1, home)
    Destination = Best(copper, "Worth", "Enemy", "Enemy_Destination", 1, home)
    NoThreat = Best(copper, "Worth", "Enemy", "No_Threat", 1, home)
    OwnPlanet = Best(copper, "Worth", "Friendly", "Friendly_Only", 1, home)
    SingleHop = Best(copper, "Worth", "Enemy", "Single_Hop_Disconnected", 1, home)
    Low = Best(copper, "Worth", "Enemy", "Low_Threat", 1, home)
    Medium = Best(copper, "Worth", "Enemy", "Medium_Threat", 1, home)
    ViaShip = Best(copper, "Worth", "Enemy", "Enemy_Undefended", 1, ship)
    ViaTarget = Best(copper, "Worth", "Enemy", "Enemy_Undefended", 1, Kept)
    Adrift = Best(copper, "Worth", "Enemy", "Enemy_Undefended", 1, drifting)
    NoSource = Best(copper, "Worth", "Enemy", "Enemy_Undefended")
    Near = Best(copper, "Worth", "Enemy", "Any", 1, home, 100)
    Nearer = Best(copper, "Worth", "Enemy", "Any", 1, home, 99)
    Unlimited = Best(copper, "Worth", "Enemy", "Any", 1, home, 0)
    local goal = FindPlanet("Planet_3")
    local path = Find_Path(copper, home, goal)
    PathEnds = path[1] == home and path[table.getn(path)] == goal
    PathOfTarget = table.getn(Find_Path(copper, home, Kept)) == table.getn(path)
    Span = home.Get_Distance(goal) == goal.Get_Distance(home) and home.Get_Distance(home) == 0 and ship.Get_Distance(Kept) >= 0
    Done = true
    while true do
        coroutine.yield(true)
        Later = Kept.Is_Valid() and Kept.Get_Game_Object() == FindPlanet("Planet_3")
    end
end
)LUA";
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "targets_" + std::to_string(workers), body, false, 4242, executor, galaxy.players, [&] { return galaxy.snapshot; });
        for (const auto& row : run.first.diagnostics) expect(false, "WST-133 unexpected diagnostic: " + row.message);
        expect(flag_global(run, "Done") && flag_global(run, "Valid") && flag_global(run, "NotPlanet") && flag_global(run, "SameTarget"),
            "WST-133 the answer is a valid AI target, not the planet; Get_Game_Object is the planet; names match without case or spaces");
        const auto is = [&](std::string_view name, std::int64_t wanted, const std::string& text) {
            const auto got = integer_global(run, name);
            expect(got == wanted, "WST-133 " + text + " (" + std::string(name) + " is " + std::to_string(got) + ")");
        };
        is("Enemy", 3, "an enemy search skips the restricted and the unrevealed planet");
        is("Friendly", 1, "a planet of the player itself is Friendly");
        is("Neutral", 4, "a planet of a neutral faction is Neutral");
        is("All", 3, "an ally's planet is offered under no application");
        is("AllyFriendly", 5, "the ally finds its own planet");
        is("BattleFlag", 0, "a battle-map application matches no planet");
        is("Zero", 0, "scores of zero find nothing");
        is("Undefended", 8, "Enemy_Undefended takes the only enemy planet whose route has no threat, one that reveals itself");
        is("Destination", 8, "Enemy_Destination has the same threat limit");
        is("NoThreat", 8, "No_Threat has the same threat limit");
        is("OwnPlanet", 1, "the source planet itself is always reachable");
        is("SingleHop", 2, "Single_Hop_Disconnected leaves the last hop's threat out");
        is("Low", 8, "Low_Threat uses its authored tolerance");
        is("Medium", 3, "Medium_Threat passes the starbase and rejects a planet without a route");
        is("ViaShip", 3, "an object stands for the planet it is at");
        is("ViaTarget", 3, "an AI target is a source");
        is("Adrift", 3, "a live object at no planet leaves the search without a source");
        is("NoSource", 3, "without a source no route is asked");
        is("Near", 2, "the distance is inclusive and measured from the source");
        is("Nearer", 0, "a planet beyond the distance is rejected");
        is("Unlimited", 3, "a distance of zero is no limit");
        expect(flag_global(run, "PathEnds") && flag_global(run, "PathOfTarget"),
            "Find_Path answers the AI's route as planets from the source to the destination, which may be an AI target (GA-02, WGA-465)");
        expect(flag_global(run, "Span"), "Get_Distance measures between planets, objects and AI targets (GA-21)");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "WST-133 the search agrees across worker counts");

        // An AI target in a script's variable is saved like any other handle.
        const auto saved = take(run.scripts.save());
        auto restored = take(cpn::create_galactic_story_scheduler(*run.content, story_config(4242), false, galaxy.players, [&] { return galaxy.snapshot; }));
        take(restored.load(saved));
        auth::ServiceOptions options; options.time_tick = 2;
        take(run.scripts.service(executor, options));
        take(restored.service(executor, options));
        const auto kept = take(restored.read_global(run.instance, "Kept"));
        const auto* handle = kept ? std::get_if<auth::Handle>(&kept->data) : nullptr;
        const auto later = take(restored.read_global(run.instance, "Later"));
        expect(handle && handle->kind == cpn::handle_story_ai_target && handle->id == 3 && later && std::get_if<bool>(&later->data) && std::get<bool>(later->data)
            && take(restored.state_hash()) == take(run.scripts.state_hash()), "WST-133 a save that holds an AI target loads and runs on the same");
    }

    // RGC-198: one 15-bit step of the game stream when a draw is made, none when the best is certain.
    const auto rolls = [&](const std::string& name, const std::string& call) {
        auto run = run_scripted(root, name, "function main() local copper = Find_Player(\"Copper\") " + call
            + " First = GameRandom(0, 32766) Second = GameRandom(0, 32766) end", false, 4242, eawr::sim::InlineExecutor{}, galaxy.players, [&] { return galaxy.snapshot; });
        return std::pair{integer_global(run, "First"), integer_global(run, "Second")};
    };
    const auto plain = rolls("rolls_plain", "");
    expect(rolls("rolls_certain", "FindTarget.Reachable_Target(copper, \"Worth\", \"Enemy\", \"Any\", 1)") == plain
        && rolls("rolls_single", "FindTarget.Reachable_Target(copper, \"Worth\", \"Friendly\", \"Any\", 0.5)") == plain,
        "WST-133 probability 1 and a single candidate draw nothing");
    expect(rolls("rolls_drawn", "FindTarget.Reachable_Target(copper, \"Worth\", \"Enemy\", \"Any\", 0.5)").first == plain.second,
        "WST-133 a draw is one step of the story script's game stream");
    auto spread = run_scripted(root, "spread", std::string(target_helpers) + R"LUA(
function main()
    BestCount, Other, Bad = 0, 0, 0
    for i = 1, 400 do
        local found = Best(Find_Player("Copper"), "Worth", "Enemy", "Any", 0.5)
        if found == 3 then BestCount = BestCount + 1 elseif found == 2 or found == 8 or found == 9 then Other = Other + 1 else Bad = Bad + 1 end
    end
end
)LUA", false, 4242, eawr::sim::InlineExecutor{}, galaxy.players, [&] { return galaxy.snapshot; });
    const auto best = integer_global(spread, "BestCount");
    expect(integer_global(spread, "Bad") == 0 && best + integer_global(spread, "Other") == 400 && best > 140 && best < 260,
        "WST-133 with probability 0.5 the best target wins about half the draws (" + std::to_string(best) + " of 400)");

    // A bad argument warns with the debug build's text and answers nothing; the script runs on.
    const std::vector<std::pair<std::string, std::string>> bad{
        {"copper, \"Worth\", \"Enemy\"", "Invalid number of parameters: expected between 4 and 7, got 3."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", 1, home, 1, 1", "Invalid number of parameters: expected between 4 and 7, got 8."},
        {"1, \"Worth\", \"Enemy\", \"Any\"", "Parameter 1 is not a valid AI player."},
        {"Find_Player(\"Indigo\"), \"Worth\", \"Enemy\", \"Any\"", "Parameter 1 is not a valid AI player."},
        {"copper, home, \"Enemy\", \"Any\"", "Parameter 2 is not a valid string"},
        {"copper, \"No_Such\", \"Enemy\", \"Any\"", "unrecognized perception function No_Such."},
        {"copper, \"Worth\", home, \"Any\"", "Parameter 3 is not a valid string."},
        {"copper, \"Worth\", \"Enemy | Foe\", \"Any\"", "unrecognized goal application Enemy | Foe."},
        {"copper, \"Worth\", \"Enemy | Global\", \"Any\"", "can't find a target for a global goal!"},
        {"copper, \"Worth\", \"Enemy\", home", "Parameter 4 is not a valid string."},
        {"copper, \"Worth\", \"Enemy\", \"Anywhere\"", "unrecognized goal reachability Anywhere."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", \"x\"", "fifth parameter is not a valid number."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", 0", "Probability of selecting best target is not in (0,1]."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", 1.5", "Probability of selecting best target is not in (0,1]."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", 1, \"home\"", "Parameter 6 is not a valid AI target or game object."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", 1, home, \"x\"", "Seventh parameter is not a valid number."},
        {"copper, \"Worth\", \"Enemy\", \"Any\", 1, drifting, 5", "a distance needs a source that is at a planet."}};
    std::string calls = "function main() local copper, home = Find_Player(\"Copper\"), FindPlanet(\"Planet_1\") local drifting = Find_First_Object(\"Drifting_Ship\") Nothing = 0\n";
    for (const auto& [arguments, text] : bad) { static_cast<void>(text); calls += "if FindTarget.Reachable_Target(" + arguments + ") == nil then Nothing = Nothing + 1 end\n"; }
    auto refused = run_scripted(root, "refused", calls + "Done = true end", false, 4242, eawr::sim::InlineExecutor{}, galaxy.players, [&] { return galaxy.snapshot; });
    expect(flag_global(refused, "Done") && integer_global(refused, "Nothing") == static_cast<std::int64_t>(bad.size())
        && refused.first.diagnostics.size() == bad.size() && count_code(refused.first, auth::codes::script_warning) == bad.size(),
        "WST-133 every bad argument answers nothing, warns once and lets the script run on");
    for (std::size_t index = 0; index < std::min(bad.size(), refused.first.diagnostics.size()); ++index)
        expect(refused.first.diagnostics[index].message.find("FindTarget -- " + bad[index].second) != std::string::npos,
            "WST-133 the warning reads: " + bad[index].second + " (got: " + refused.first.diagnostics[index].message + ")");

    auto unrouted = run_scripted(root, "unrouted", "function main() local home = FindPlanet(\"Planet_1\") Nothing = Find_Path(Find_Player(\"Indigo\"), home, home) == nil "
        "and Find_Path(Find_Player(\"Copper\"), home) == nil Done = true end", false, 4242, eawr::sim::InlineExecutor{}, galaxy.players, [&] { return galaxy.snapshot; });
    expect(flag_global(unrouted, "Done") && flag_global(unrouted, "Nothing") && count_code(unrouted.first, auth::codes::script_warning) == 2,
        "Find_Path refuses a player without an AI and a wrong argument count with a warning (GA-02)");

    // TR's custom campaigns call Find_Path for the human faction, whose campaign assigns it SandboxHuman (WGA-02).
    auto human = galaxy.players;
    for (auto& row : human.players) if (row.faction == "Indigo") { row.ai = false; row.human = true; row.ai_player = true; }
    auto custom = run_scripted(root, "human_path", "function main() local me = Find_Player(\"Indigo\") local home = FindPlanet(\"Planet_1\") "
        "local goal = FindPlanet(\"Planet_3\") local path = Find_Path(me, home, goal) local hops = table.getn(path) "
        "Ends = path[1] == home and path[hops] == goal Done = true end", false, 4242, eawr::sim::InlineExecutor{}, human, [&] { return galaxy.snapshot; });
    expect(flag_global(custom, "Done") && flag_global(custom, "Ends") && custom.first.diagnostics.empty(),
        "GA-02 Find_Path answers for a human who holds an AI player");

    auto searching = run_scripted(root, "human_target", std::string(target_helpers) + "function main() Found = Best(Find_Player(\"Indigo\"), \"Worth\", \"Enemy\", \"Any\", 1) end",
        false, 4242, eawr::sim::InlineExecutor{}, human, [&] { return galaxy.snapshot; });
    expect(integer_global(searching, "Found") == 5 && searching.first.diagnostics.empty(),
        "WST-133 FindTarget answers for a human who holds an AI player with the best enemy planet");

    // An equation that does not evaluate for a planet skips the planet; our report names it.
    auto poorer = galaxy.players; poorer.planet_base_income.erase(3);
    auto skipped = run_scripted(root, "skipped", std::string(target_helpers) + "function main() Found = Best(Find_Player(\"Copper\"), \"Worth\", \"Enemy\", \"Any\") end",
        false, 4242, eawr::sim::InlineExecutor{}, poorer, [&] { return galaxy.snapshot; });
    expect(integer_global(skipped, "Found") == 2 && skipped.first.diagnostics.size() == 1
        && skipped.first.diagnostics.front().message.find("skipped 1 candidates") != std::string::npos,
        "WST-133 a planet the equation cannot be evaluated for is skipped");

    // Objects of the same step, through the story batch: the planet they are at, also as a search's source.
    auto log = std::make_shared<SpawnLog>();
    auto spawned = run_spawn(root, "target_step", R"LUA(
function main()
    local fleet = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))[1]
    AtPlanet = fleet.Get_Planet_Location() == FindPlanet("Planet_Probe")
    Done = true
end
)LUA", log, eawr::sim::InlineExecutor{}, galaxy.snapshot);
    expect(flag_global(spawned, "Done") && flag_global(spawned, "AtPlanet"),
        "GA-06 Get_Planet_Location answers for an object spawned earlier in the same step");

    // A story naming the search gets the perception equations.
    const auto data = root / "target_scope" / "loose";
    std::filesystem::remove_all(root / "target_scope");
    write(data / "scripts" / "story" / "Target_Script.lua", "function main() FindTarget.Reachable_Target() end");
    eawr::vfs::MountSpec mount; mount.layer_id = "story-target-scope"; mount.data_root = data;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
    const std::vector<st::SubPlotDef> plots{sub("T.xml", "Target_Script", {})};
    expect(take(cpn::GalacticStoryScripts::load(files, plots))->uses_perception(), "WST-133 a story naming Reachable_Target asks for the perception equations");
}
// A removed script has no globals to read, so the reason it was removed is shown instead.
bool stays(const auth::ServiceReport& report, const std::string& name) {
    expect(report.removed_instances.empty(), name + " was removed: " + (report.diagnostics.empty() ? "" : report.diagnostics.back().message));
    return report.removed_instances.empty();
}
// #9029: Halo's morale script asks for the path between every two planets of a large galaxy in one step.
void story_many_calls(const std::filesystem::path& root) {
    const auto galaxy = target_galaxy(root);
    const auto cut = target_galaxy(root / "cut", 2); // planet 2 is closed, and with it the only way from 1 to 3
    const std::string body = R"LUA(
function main()
    local copper, amber = Find_Player("Copper"), Find_Player("Amber")
    local home, goal = FindPlanet("Planet_1"), FindPlanet("Planet_3")
    Hops = 0
    for i = 1, 160000 do Hops = Hops + table.getn(Find_Path(copper, home, home)) end -- a short answer: garbage counts until the step ends
    Other = table.getn(Find_Path(amber, home, goal))
    Again = table.getn(Find_Path(copper, home, goal))
    Done = true
    coroutine.yield(true)
    Closed = table.getn(Find_Path(copper, home, goal))
    while true do coroutine.yield(true) end
end
)LUA";
    auto shown = galaxy.snapshot;
    auto run = run_scripted(root, "many_paths", body, false, 4242, eawr::sim::InlineExecutor{}, galaxy.players, [&shown] { return shown; });
    if (!stays(run.first, "the script of many paths")) return;
    expect(flag_global(run, "Done") && run.first.diagnostics.empty(),
        "WGA-465 a script may ask for a path as often as it likes in one step: a call reads the table, it does not rebuild it");
    expect(integer_global(run, "Hops") == 160000 && integer_global(run, "Again") == 3 && integer_global(run, "Other") == 3,
        "WGA-465 every call answers its route, for each player from its own table");
    shown = cut.snapshot;
    auth::ServiceOptions options; options.time_tick = 2;
    if (!stays(take(run.scripts.service(eawr::sim::InlineExecutor{}, options)), "the script of many paths, a step later,")) return;
    expect(integer_global(run, "Closed") == 0, "WGA-465 a changed galaxy answers from its own table (got "
        + std::to_string(integer_global(run, "Closed")) + ")");
}
// #9029: Halo's start script hands every unit it placed to the AI, which warns once for each of the human's.
void story_many_warnings(const std::filesystem::path& root) {
    auto log = std::make_shared<SpawnLog>(); log->ai_owner = false; // the owner has no AI pool: every hand-off warns
    auto spawned = run_spawn(root, "many_warnings", R"LUA(
function main()
    local made = Spawn_Unit(Find_Object_Type("Hero_Probe"), FindPlanet("Planet_Probe"), Find_Player("Copper"))[1]
    for i = 1, 3000 do made.Prevent_AI_Usage(false) end
    GlobalValue.Set("Placed", 1)
    Done = true
    while true do coroutine.yield(true) end
end
)LUA", log);
    if (!stays(spawned.first, "the script of many warnings")) return;
    expect(flag_global(spawned, "Done") && spawn_count(*log) >= 1
        && std::any_of(spawned.first.commands.begin(), spawned.first.commands.end(), [](const auto& row) { return row.verb == auth::global_value_command; }),
        "a script whose calls warn thousands of times in one step goes on, and what it created stays");
    expect(count_code(spawned.first, auth::codes::logical_quota) == 0
        && std::count_if(spawned.first.diagnostics.begin(), spawned.first.diagnostics.end(),
            [](const auto& row) { return row.message.find("were dropped this service") != std::string::npos; }) == 1,
        "the surplus warnings are dropped, with one line that says so");
}
void story_long_finite_pump(const std::filesystem::path& root) {
    const std::string body = R"LUA(
function main()
    local total = 0
    for i = 1, 2000000 do total = total + i end
    Done = total > 0
end
)LUA";
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto run = run_scripted(root, "long_" + std::to_string(workers), body, false, 4242, executor, {}, {});
        expect(run.first.diagnostics.empty() && flag_global(run, "Done"), "a long finite story pump completes without retirement");
        const auto hash = take(run.scripts.state_hash());
        if (reference.empty()) reference = hash;
        expect(hash == reference, "the long finite story pump agrees across worker counts");
    }
}
} // namespace

int case_galactic_story_script_host_tests(int argc, char** argv) {
    try {
        engine_requests_callbacks();
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-script-host");
        object_modules(root / "object-modules");
        object_module_search(root / "object-module-search");
        host(root);
        pending_call_checkpoint(root);
        scoring_definitions(root / "scoring");
        scoring_mode_start(root / "scoring-mode");
        scoring_live_event(root / "scoring-live");
        scoring_only_campaign(root / "scoring-only");
        scoring_restore(root / "scoring-restore");
        distribution_draw_bits(root / "random");
        distribution_contract(root / "random");
        debug_sinks(root / "random");
        random_streams(root / "random");
        distribution_state(root / "random");
        player_lookup(root / "players");
        game_mode_and_human(root / "human-mode");
        planet_lookup(root / "planets");
        live_object_and_difficulty(root / "objects");
        story_find_all_objects(root / "find_all");
        story_weighted_lists_and_service(root / "weighted-lists");
        player_economy_and_effects(root / "effects");
        next_starbase_type(root / "next-base");
        type_lock_and_affiliation_reads(root / "type-lock");
        advisor_hints_switch(root / "hints");
        tutorial_flags(root / "tutorial-flags");
        spawn_bindings(root / "spawn");
        plot_parameter_handles(root / "plot-parameters");
        story_world_reads(root / "world-reads");
        story_can_move(root / "can-move");
        story_script_evaluators(root / "evaluators");
        scoring_planet_type(root / "scoring-planet");
        thread_and_fleet_assembly(root / "assemble");
        story_money_and_despawn(root / "money");
        object_binding_primitives();
        object_perception_unavailable();
        event_submitted_during_publication_survives_save();
        object_sale_bindings();
        object_type_reach_bindings();
        object_global_values(root);
        object_registration_order(root);
        object_bad_tech_type();
        object_script_error_message(root);
        object_start_time_bindings(root);
        object_particle_attach(root);
        unplaced_type_identities();
        object_session_mode(root);
        unplaced_type_reach(root);
        attached_object_calls_native(root / "attached-object");
        story_long_finite_pump(root / "long-finite");
        story_fleet_moves(root / "fleet-moves");
        invade_keeps_the_script_order(root / "invade-order");
        story_orbit_distance(root);
        story_find_target(root / "find-target");
        story_many_calls(root / "many-calls");
        story_many_warnings(root / "many-warnings");
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
