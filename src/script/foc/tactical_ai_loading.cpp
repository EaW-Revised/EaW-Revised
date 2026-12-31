// FoC tactical space AI host (#79, docs/behaviour/foc-tactical-ai.md "#79 host").
// Engine rules cite the host rules FH-xx of that note; each names its evidence.

#include "eawr/script/foc/tactical_ai.hpp"

#include "ai_mode.hpp"
#include "galactic_ai_plans.hpp"
#include "tactical_ai_internal.hpp"
#include "eawr/script/authoritative/manifest_pins.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace eawr::script::foc {
namespace tactical_ai_detail {

namespace tactical = sim::tactical;
namespace math = sim::math;
using authoritative::Binding;
using authoritative::BindingContext;
using authoritative::Handle;
using authoritative::ScriptEvent;
using authoritative::ScriptScheduler;
using authoritative::Value;
using authoritative::ValueList;
using numeric::LuaNumber;

using namespace detail;

namespace {

// ---- Contrast weights (FH-30) -----------------------------------------------------------

// Runs PGAICommands' Base_Definitions as a plan definition load (PlanDefinitionLoad, which
// calls Set_Contrast_Values) and hands each EnemyContrastTypes entry and its
// FriendlyContrastTypes list to the host. Host glue, not a retail script.
constexpr char contrast_loader_path[] = "EAWR/FOC_CONTRAST_LOADER.LUA";
constexpr char contrast_loader[] = R"LUA(
require("PGAICommands")
PlanDefinitionLoad = true
Base_Definitions()
for index, enemy in pairs(EnemyContrastTypes) do
    _EAWR_Contrast(enemy, FriendlyContrastTypes[index])
end
)LUA";

} // namespace

std::vector<std::string> contrast_script_directories() { return {"Data/Scripts/Library/"}; }

core::Result<ScriptModules> read_contrast_modules(const vfs::Vfs& files) {
    const auto directories = contrast_script_directories();
    return authoritative::read_script_directories(files, directories);
}

core::Result<void> load_contrast(Host& host, const ScriptModules& modules,
    std::vector<std::string>* const script_faults) {
    authoritative::ModuleManifest manifest;
    for (const auto& [path, bytes] : modules) {
        if (auto added = manifest.add(path, bytes); !added) return added;
    }
    if (auto added = manifest.add(contrast_loader_path, contrast_loader); !added) return added;
    authoritative::SessionConfig config;
    config.preserve_output_on_lua_error = true;
    config.seed = host.setup.seed;
    config.tick_duration = authoritative::TickDuration{tactical::tick_numerator, tactical::tick_denominator};
    config.script_directories = contrast_script_directories();
    auto scripts = ScriptScheduler::create(std::move(config), std::move(manifest));
    if (!scripts) return core::Result<void>::failure(scripts.error());
    struct Lists {
        std::vector<std::pair<std::vector<std::string>, std::vector<LuaNumber>>> lists;
        std::vector<std::pair<std::string, std::uint64_t>> enemies;
    };
    auto lists = std::make_shared<Lists>();
    std::vector<core::Diagnostic> errors;
    const auto check = [&](core::Result<void> added) {
        if (!added) errors.push_back(added.error());
    };
    check(scripts.value().register_binding("WeightedTypeList.Create", [lists](BindingContext&, const ValueList&) {
        lists->lists.emplace_back();
        return one(handle(handle_type_list, lists->lists.size()));
    }));
    check(scripts.value().register_method(handle_type_list, "Parse", [lists](BindingContext& context, const ValueList& arguments) -> core::Result<ValueList> {
        if (arguments.size() != 3) return fail("Parse expects names and weights");
        const auto* names = std::get_if<std::vector<Value>>(&arguments[1].data);
        const auto* weights = std::get_if<std::vector<Value>>(&arguments[2].data);
        if (names == nullptr || weights == nullptr) return fail("Parse expects two lists");
        auto& list = lists->lists.at(std::get<Handle>(arguments[0].data).id - 1);
        list = {};
        // Debug build (GOL-18): the names drive the pass; surplus weights are ignored. The first name without a weight logs one
        // warning, keeps the pairs before it and the script goes on; an entry that is not a text name and a number is
        // reported and skipped.
        for (std::size_t index = 0; index < names->size(); ++index) {
            if (index >= weights->size()) {
                context.report(authoritative::codes::script_warning, "WeightedTypeList.Parse: types and weights are mismatched");
                break;
            }
            const std::string* name = as_text((*names)[index]);
            const auto* weight = std::get_if<LuaNumber>(&(*weights)[index].data);
            if (name == nullptr || weight == nullptr) {
                context.report(authoritative::codes::script_warning, "WeightedTypeList.Parse: invalid entry " + std::to_string(index + 1));
                continue;
            }
            list.first.push_back(upper(*name));
            list.second.push_back(*weight);
        }
        return none();
    }));
    check(scripts.value().register_binding("_EAWR_Contrast", [lists](BindingContext&, const ValueList& arguments) -> core::Result<ValueList> {
        const Handle* list = arguments.size() == 2 ? as_handle(arguments[1], handle_type_list) : nullptr;
        if (list == nullptr || as_text(arguments[0]) == nullptr) return fail("expects an enemy type and a list");
        lists->enemies.emplace_back(upper(*as_text(arguments[0])), list->id);
        return none();
    }));
    for (const char* name : {"_OuputDebug", "_MessagePopup"}) check(scripts.value().register_binding(name, noop()));
    // This scheduler only creates its one instance and is never serviced, so a library ScriptError (GOL-20) goes to the notes.
    auto error_sinks = authoritative::script_error_sinks([script_faults](std::string message) {
        if (script_faults != nullptr) script_faults->push_back("AI contrast definitions: " + std::move(message));
    });
    check(scripts.value().register_binding("_ScriptMessage", std::move(error_sinks.script_message)));
    check(scripts.value().register_binding("DumpCallStack", std::move(error_sinks.dump_call_stack)));
    if (!errors.empty()) return core::Result<void>::failure(errors.front());
    if (auto created = scripts.value().create_instance(1, contrast_loader_path); !created) {
        // Owner rule 2026-12-08: a script fault is never stricter than retail. Retail reports a library that does not
        // load and goes on, so the battle starts with the contrast the loader set before it failed (none, for a chunk
        // that never ran); this host only reports it.
        if (script_faults == nullptr || !is_script_fault(created.error())) return created;
        script_faults->push_back("AI contrast definitions not loaded: " + created.error().code + " " + created.error().message);
    }
    for (const auto& [enemy, list_id] : lists->enemies) {
        const auto category = host.setup.content.categories.find(enemy);
        if (category == host.setup.content.categories.end() || list_id == 0 || list_id > lists->lists.size()) continue;
        if (std::find(host.contrast_order.begin(), host.contrast_order.end(), category->second) == host.contrast_order.end()) {
            host.contrast_order.push_back(category->second);
        }
        auto& entries = host.contrast[category->second];
        const auto& [names, weights] = lists->lists[list_id - 1];
        for (std::size_t index = 0; index < names.size(); ++index) {
            // FH-30: a name is a category, else an object type.
            ContrastEntry entry;
            entry.weight = weights[index];
            if (const auto bit = host.setup.content.categories.find(names[index]); bit != host.setup.content.categories.end()) {
                entry.category_bits = bit->second;
            } else if (const auto type = host.types_by_name.find(names[index]); type != host.types_by_name.end()) {
                entry.type = type->second->type_id;
            } else {
                continue;
            }
            entries.push_back(entry);
        }
    }
    return core::Result<void>::success();
}

// ---- The goal system (#449) --------------------------------------------------------------

namespace {

// plan_paths has already excluded nested folders and non-plan directories.
bool selected_directory(const std::string& path, const ai::AiMode& mode) {
    const auto directory = upper(path.substr(0, path.rfind('/') + 1));
    return directory == "DATA/SCRIPTS/AI/" || directory == upper(std::string(mode.script_directory))
        || directory == "DATA/SCRIPTS/AI/STORYARC/" || directory == "DATA/SCRIPTS/INTERVENTIONS/";
}

std::string plan_stem(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    std::string name = path.substr(slash == std::string::npos ? 0 : slash + 1);
    const auto extension = name.rfind('.');
    if (extension != std::string::npos) name.resize(extension);
    return name;
}

} // namespace

// PL-10: each selected plan's definition load (PlanDefinitionLoad, Base_Definitions) runs in its
// own instance; host glue hands the globals it leaves to the engine.
core::Result<std::vector<ai::PlanDef>> load_plans(const HostPtr& host, const ai::AiData& catalog,
    const ScriptModules& modules, std::vector<std::string>& notes, const std::set<std::string>* selected_goals, std::vector<std::string>* summary,
    std::vector<std::string>* registered_names) {
    using PlansResult = core::Result<std::vector<ai::PlanDef>>;
    authoritative::ModuleManifest manifest;
    for (const auto& [path, bytes] : modules) {
        if (auto added = manifest.add(path, bytes); !added) return PlansResult::failure(added.error());
    }
    const ai::AiMode& mode = ai::ai_mode(host->setup.domain);
    const auto paths = ai::galactic_goals::plan_paths(modules, true);
    for (const std::string& path : paths) {
        // L-03a / ML-33: require substitutes the request verbatim. Keep the
        // admitted logical directory so root-level AI plans resolve too.
        const std::string loader = "require(\"" + path.substr(0, path.rfind('.')) + "\")\n"
            "PlanDefinitionLoad = true\n"
            "Base_Definitions()\n"
            "_EAWR_Plan(Category, TaskForce, IgnoreTarget, MagicPlan, AllowFreeStoreUnits, AllowEngagedUnits,\n"
            "    PerFailureContrastAdjust, MinContrastScale, MaxContrastScale, RequiredCategories)\n";
        if (auto added = manifest.add("EAWR/PLAN_LOADER/" + upper(path) + ".LUA", loader); !added) {
            return PlansResult::failure(added.error());
        }
    }
    authoritative::SessionConfig config;
    config.preserve_output_on_lua_error = true;
    config.seed = host->setup.seed;
    config.tick_duration = authoritative::TickDuration{tactical::tick_numerator, tactical::tick_denominator};
    config.script_directories = {"Data/Scripts/Library/", std::string(mode.script_directory)};
    auto scripts = ScriptScheduler::create(std::move(config), std::move(manifest));
    if (!scripts) return PlansResult::failure(scripts.error());
    auto loaded = std::make_shared<std::map<std::uint64_t, ValueList>>();
    std::vector<core::Diagnostic> errors;
    register_globals(scripts.value(), host, errors);
    register_methods(scripts.value(), host, errors);
    register_battle_object_bindings(scripts.value(), host, errors);
    register_tactical_presentation(scripts.value(), host, errors);
    if (auto added = scripts.value().register_binding("_EAWR_Plan", [loaded](BindingContext& context, const ValueList& arguments) {
            (*loaded)[context.instance()] = arguments;
            return none();
        });
        !added) {
        errors.push_back(added.error());
    }
    if (!errors.empty()) return PlansResult::failure(errors.front());
    std::vector<ai::PlanDef> plans;
    std::set<std::string> registered;
    if (registered_names) registered_names->clear();
    std::size_t outside_selection{};
    std::uint64_t instance = 1;
    for (const std::string& path : paths) {
        const bool selected = selected_directory(path, mode);
        const std::string name = plan_stem(path);
        if (auto created = scripts.value().create_instance(instance, "EAWR/PLAN_LOADER/" + upper(path) + ".LUA"); !created) {
            if (selected) notes.push_back(name + ": " + created.error().code + " " + created.error().message);
            ++instance;
            continue;
        }
        const auto found = loaded->find(instance);
        ++instance;
        if (found == loaded->end()) {
            if (selected) notes.push_back(name + ": the definition load left nothing");
            continue;
        }
        // RGC-162 / PL-01: the first valid definition owns the name even if this host
        // never materializes its forces. Keep unrelated modes out of tactical diagnostics.
        std::vector<std::string> ignored;
        const auto definition = ai::galactic_goals::parse_plan_definition(path, found->second, ignored);
        if (!definition) {
            if (selected) notes.push_back(definition.error().message);
            continue;
        }
        const auto& row = definition.value();
        // RGC-162: a plan without a known goal is refused and takes no place among the registered names.
        if (!ai::galactic_goals::has_known_goal(row, catalog)) {
            if (selected) notes.push_back(name + ": " + ai::galactic_goals::no_known_goal_note);
            continue;
        }
        if (!registered.insert(row.name).second) continue;
        if (registered_names) registered_names->push_back(row.name);
        if (!selected) continue;
        if (selected_goals && std::none_of(row.goals.begin(), row.goals.end(), [&](const auto& goal) {
                return selected_goals->contains(goal);
            })) {
            ++outside_selection;
            continue;
        }
        auto plan = ai::build_plan(*host, name, path, found->second, notes);
        if (!plan) {
            notes.push_back(plan.error().code + " " + plan.error().message);
            continue;
        }
        plans.push_back(std::move(plan).value());
    }
    // Saved plan indices still refer to the tactical host's byte-path order.
    std::sort(plans.begin(), plans.end(), [](const auto& a, const auto& b) { return a.module < b.module; });
    // The count of what loaded is no fault: a caller that publishes `notes` as diagnostics passes `summary` and journals this line alone.
    if (selected_goals) (summary ? *summary : notes).push_back(std::string("AI selected ") + (host->setup.domain == tactical::BattleDomain::land ? "land" : "space") + " plan definitions loaded=" + std::to_string(plans.size())
        + ", outside selection=" + std::to_string(outside_selection));
    return PlansResult::success(std::move(plans));
}

namespace {
constexpr std::string_view goal_category_converter = "AIGoalCategoryType";

std::string enum_path(const std::string_view name) {
    std::string path = "data/xml/enum/";
    for (const char character : name)
        path += character >= 'A' && character <= 'Z' ? static_cast<char>(character + ('a' - 'A')) : character;
    return path + ".xml";
}
} // namespace

// PE-01 converter constants: category masks, difficulty levels, hardpoints and authored goal categories.
ai::ConverterFunction converters(const HostPtr& host) {
    std::map<std::string, ai::Real, std::less<>> goal_categories;
    const auto goal_path = upper(enum_path(goal_category_converter));
    for (const auto& [path, text] : host->setup.xml) {
        if (upper(path) != goal_path) continue;
        const auto document = ai::parse_xml(path, text);
        if (!document) break;
        for (const auto& entry : document.value().children) {
            const auto number = ai::trimmed(entry.text);
            std::int64_t value{};
            const auto parsed = std::from_chars(number.data(), number.data() + number.size(), value);
            if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size())
                goal_categories.emplace(upper(entry.name), LuaNumber(value));
        }
        break;
    }
    return [host, goal_categories = std::move(goal_categories)](std::string_view converter,
        std::string_view value) -> std::optional<ai::Real> {
        const std::string name = upper(converter);
        if (name == upper(goal_category_converter)) {
            const auto found = goal_categories.find(upper(ai::trimmed(value)));
            return found == goal_categories.end() ? std::nullopt : std::optional<ai::Real>{found->second};
        }
        if (name == "GAMEOBJECTCATEGORYTYPE" || name == "GAMEOBJECTPROPERTIESTYPE") {
            const auto& entries = name == "GAMEOBJECTCATEGORYTYPE"
                ? host->setup.content.categories : host->setup.content.properties;
            std::uint64_t bits = 0;
            for (const std::string& part : ai::split_names(value, "|")) {
                const auto found = entries.find(upper(part));
                if (found == entries.end()) return std::nullopt;
                bits |= found->second;
            }
            return LuaNumber(static_cast<std::int64_t>(bits));
        }
        if (name == "DIFFICULTYLEVELTYPE") {
            const std::string level = upper(ai::trimmed(value));
            if (level == "EASY") return LuaNumber(0);
            if (level == "NORMAL") return LuaNumber(1);
            if (level == "HARD") return LuaNumber(2);
            return std::nullopt;
        }
        if (name == "HARDPOINTTYPE") { // PE-38
            const auto found = hard_point_type_value(upper(ai::trimmed(value)));
            return found ? std::optional<LuaNumber>{LuaNumber(static_cast<std::int64_t>(*found))} : std::nullopt;
        }
        return std::nullopt;
    };
}

} // namespace tactical_ai_detail

using namespace detail;
using namespace tactical_ai_detail;

std::vector<std::string> required_xml() { return required_xml(tactical::BattleDomain::space); }

std::vector<std::string> required_xml(const tactical::BattleDomain domain) {
    auto paths = ai::ai_xml_files(domain);
    paths.push_back(enum_path(goal_category_converter));
    return paths;
}

std::vector<std::string> required_modules(const AiSetup& setup, const bool include_object_roots) {
    std::vector<std::string> paths{
        "Data/Scripts/Library/PGCommands.lua",
        "Data/Scripts/Library/PGBaseDefinitions.lua",
        "Data/Scripts/Library/PGBase.lua",
        "Data/Scripts/Library/PGDebug.lua",
        "Data/Scripts/Library/PGAICommands.lua"};
    for (const auto& player : setup.players) {
        if (!player.ai) continue;
        const auto path = freestore_module(setup, player);
        if (std::find(paths.begin(), paths.end(), path) == paths.end()) paths.push_back(path);
    }
    if (setup.players.empty()) paths.push_back(setup.freestore_module);
    if (setup.bounds && !setup.xml.empty()) {
        const auto list = plan_library_modules();
        paths.insert(paths.end(), list.begin(), list.end());
    }
    // SOS-01/45: authored module names are data, never a stock admission list.
    std::set<std::string> objects;
    for (const auto& type : setup.content.types) {
        const auto script = upper(type.lua_script);
        if (admitted_object_script(script)) objects.insert(script);
    }
    for (const AiHintObject* marker : scripted_map_objects(setup)) objects.insert(upper(marker->lua_script));
    if (!objects.empty()) paths.push_back("Data/Scripts/Library/PGStateMachine.lua");
    // SOS-17: the stock Sundered Heart script also requires its hero-plan library.
    if (objects.contains("SUNDERED_HEART")) paths.push_back("Data/Scripts/GameObject/HeroPlanAttach.lua");
    if (include_object_roots)
        for (const auto& script : objects) paths.push_back("Data/Scripts/GameObject/" + script + ".lua");
    return paths;
}

std::map<std::string, std::vector<std::string>> object_script_modules(const AiSetup& setup) {
    std::map<std::string, std::vector<std::string>> roots;
    for (const auto& type : setup.content.types) {
        const auto script = upper(type.lua_script);
        if (!admitted_object_script(script)) continue;
        const auto path = "Data/Scripts/GameObject/" + script + ".lua";
        // An invalid logical path remains a hard admission failure, not a missing attachment.
        if (!authoritative::ModuleManifest::normalise(path)) continue;
        roots[path].push_back(type.name.empty() ? "type " + std::to_string(type.type_id) : type.name);
    }
    for (const AiHintObject* marker : scripted_map_objects(setup)) {
        const auto path = "Data/Scripts/GameObject/" + upper(marker->lua_script) + ".lua";
        if (authoritative::ModuleManifest::normalise(path)) roots[path].push_back("map object type " + std::to_string(marker->type));
    }
    for (auto& [path, types] : roots) {
        static_cast<void>(path);
        std::sort(types.begin(), types.end());
        types.erase(std::unique(types.begin(), types.end()), types.end());
    }
    return roots;
}

std::vector<core::Diagnostic> object_script_load_notes(
    const AiSetup& setup, const ScriptModules& modules) {
    std::set<std::string> present;
    for (const auto& [path, bytes] : modules) {
        static_cast<void>(bytes);
        if (const auto canonical = authoritative::ModuleManifest::normalise(path)) present.insert(*canonical);
    }
    std::vector<core::Diagnostic> notes;
    std::set<std::string> strict_roots;
    for (const auto& path : required_modules(setup, false)) {
        if (const auto canonical = authoritative::ModuleManifest::normalise(path)) strict_roots.insert(*canonical);
    }
    for (const auto& [path, types] : object_script_modules(setup)) {
        const auto canonical = authoritative::ModuleManifest::normalise(path);
        if (present.contains(*canonical)) continue;
        if (strict_roots.contains(*canonical)) continue;
        core::Diagnostic note;
        note.code = std::string(authoritative::codes::script_warning);
        note.severity = core::Severity::warning;
        note.logical_path = path;
        note.message = "missing object Lua root; omitting only its attachment for unit types: ";
        bool first = true;
        for (const auto& type : types) {
            if (!first) note.message += ", ";
            first = false;
            note.message += type;
        }
        notes.push_back(std::move(note));
    }
    return notes;
}

std::string freestore_module(const AiSetup& setup, const AiPlayer& player) {
    // A host may explicitly substitute a diagnostic freestore. Ordinary setup
    // keeps the default and follows the selected controller's XML instead.
    if (setup.freestore_module != AiSetup{}.freestore_module) return setup.freestore_module;
    if (player.player_type.empty()) return setup.freestore_module;
    const std::string tag = std::string(ai::ai_mode(setup.domain).freestore_tag) + "FreeStoreScript";
    for (const auto& [path, text] : setup.xml) {
        if (upper(path).find("/AI/PLAYERS/") == std::string::npos) continue;
        const auto document = ai::parse_xml(path, text);
        if (!document || upper(document.value().child_text("Name")) != upper(player.player_type)) continue;
        auto script = document.value().child_text(tag);
        if (script.empty()) return setup.freestore_module;
        if (!upper(script).ends_with(".LUA") && !upper(script).ends_with(".LC")) script += ".lua";
        return "Data/Scripts/FreeStore/" + script;
    }
    return setup.freestore_module;
}

std::vector<std::string> selected_plans(const ScriptModules& modules) {
    return selected_plans(modules, tactical::BattleDomain::space);
}

std::vector<std::string> selected_plans(const ScriptModules& modules, const tactical::BattleDomain domain) {
    const ai::AiMode& mode = ai::ai_mode(domain);
    auto paths = ai::galactic_goals::plan_paths(modules, true);
    std::erase_if(paths, [&](const auto& path) { return !selected_directory(path, mode); });
    return paths;
}

std::vector<std::string> selected_plans() {
    std::vector<std::string> paths;
    for (const char* name : {"destroyunit", "flankplan", "destroyunitminimal", "areasweep", "bombingrun", "escortplan",
             "spacescout", "hidesurpriseunits", "hidetransports", "turboattack", "turboattacklocation", "spaceartillery",
             "movetolocation", "movetolocationrush", "retreatplan", "burnunits", "ai_plan_expansiongeneric_defendspacestation",
             "tacticalmultiplayerbuildspaceunitsgeneric", "ai_plan_expansiongeneric_skirmishupgradespacestation", "purchasespaceupgradesgeneric",
             "buildrefineryspace", "buildstructurespace", "groundtospacedamage", "groundtospacedisable"}) {
        paths.push_back(std::string("Data/Scripts/AI/SpaceMode/") + name + ".lua");
    }
    paths.push_back("Data/Scripts/AI/ai_plan_expansiongeneric_generatemagiccashdrop.lua");
    return paths;
}

std::vector<std::string> plan_library_modules() {
    return {"Data/Scripts/Library/PGEvents.lua", "Data/Scripts/Library/PGTaskForce.lua"};
}

core::Result<std::vector<PlanInspection>> inspect_plans(const AiSetup& setup, const ScriptModules& modules) {
    return inspect_plans(setup, modules, selected_plans(modules, setup.domain));
}

core::Result<std::vector<PlanInspection>> inspect_plans(const AiSetup& setup,
    const ScriptModules& modules, const std::vector<std::string>& paths) {
    using InspectResult = core::Result<std::vector<PlanInspection>>;
    auto host = std::make_shared<Host>();
    host->setup = setup;
    for (const AiType& type : host->setup.content.types) {
        host->types.emplace(type.type_id, &type);
        host->types_by_name.emplace(type.name, &type);
    }
    for (const AiPlayer& player : host->setup.players) host->players.emplace(player.player, &player);
    host->view = std::make_shared<WorldView>();
    authoritative::ModuleManifest manifest;
    for (const auto& [path, bytes] : modules) {
        if (auto added = manifest.add(path, bytes); !added) return InspectResult::failure(added.error());
    }
    authoritative::SessionConfig config;
    config.preserve_output_on_lua_error = true;
    config.seed = setup.seed;
    config.tick_duration = authoritative::TickDuration{tactical::tick_numerator, tactical::tick_denominator};
    config.script_directories = {"Data/Scripts/Library/", std::string(ai::ai_mode(setup.domain).script_directory)};
    auto scripts = ScriptScheduler::create(std::move(config), std::move(manifest));
    if (!scripts) return InspectResult::failure(scripts.error());
    std::vector<core::Diagnostic> errors;
    register_globals(scripts.value(), host, errors);
    register_methods(scripts.value(), host, errors);
    register_battle_object_bindings(scripts.value(), host, errors);
    register_tactical_presentation(scripts.value(), host, errors);
    if (!errors.empty()) return InspectResult::failure(errors.front());
    std::vector<PlanInspection> plans;
    std::uint64_t instance = 1;
    for (const std::string& path : paths) {
        PlanInspection plan;
        plan.path = path;
        if (auto created = scripts.value().create_instance(instance, path); !created) {
            plan.diagnostics.push_back(created.error().code + " " + created.error().message);
            plans.push_back(std::move(plan));
            continue;
        }
        const std::uint64_t tick = scripts.value().completed_tick() + 1;
        ScriptEvent flag;
        flag.key = authoritative::EventKey{tick, producer_foc_engine, instance, 0};
        flag.target = instance;
        flag.kind = ScriptEvent::Kind::assign;
        flag.name = "PlanDefinitionLoad";
        flag.parameter = boolean(true);
        ScriptEvent load = flag;
        load.key.sequence = 1;
        load.kind = ScriptEvent::Kind::call;
        load.name = "Base_Definitions";
        load.parameter.reset();
        for (ScriptEvent* event : {&flag, &load}) {
            if (auto submitted = scripts.value().submit_event(*event); !submitted) return InspectResult::failure(submitted.error());
        }
        authoritative::ServiceOptions options;
        options.host_paced = [](std::uint64_t) { return true; };
        const sim::InlineExecutor executor;
        auto report = scripts.value().service(executor, options);
        if (!report) return InspectResult::failure(report.error());
        for (const auto& diagnostic : report.value().diagnostics) plan.diagnostics.push_back(diagnostic.code + " " + diagnostic.message);
        auto category = scripts.value().read_global(instance, "Category");
        if (category && category.value()) {
            if (const std::string* text = as_text(*category.value())) plan.category = *text;
        }
        plan.loaded = plan.diagnostics.empty();
        plans.push_back(std::move(plan));
        ++instance;
    }
    return InspectResult::success(std::move(plans));
}

} // namespace eawr::script::foc
