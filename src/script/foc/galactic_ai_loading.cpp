#include "galactic_ai_internal.hpp"
#include "eawr/script/foc/tactical_ai.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <unordered_set>
#include <limits>

namespace eawr::script::foc::galactic_ai {
namespace {
const std::string* file(const LifecycleSetup& setup, std::string_view name) {
    const auto key = ai::upper_case(name);
    for (const auto& [path, bytes] : setup.xml) if (ai::upper_case(path) == key) return &bytes;
    return nullptr;
}
template<class Value> core::Result<std::map<std::string, Value, std::less<>>> enumeration(std::string_view path, std::string_view bytes) {
    using Result = core::Result<std::map<std::string, Value, std::less<>>>;
    auto document = ai::parse_xml(path, bytes);
    if (!document) return Result::failure(document.error());
    std::map<std::string, Value, std::less<>> entries;
    for (const auto& child : document.value().children) {
        auto text = ai::trimmed(child.text);
        Value value{};
        const bool hex = text.starts_with("0x") || text.starts_with("0X");
        if (hex) text.erase(0, 2);
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, hex ? 16 : 10);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
            !entries.emplace(ai::upper_case(child.name), value).second) return Result::failure(lifecycle_error("invalid registered enum " + std::string(path)));
    }
    return Result::success(std::move(entries));
}
} // namespace

std::vector<std::string> required_xml() {
    // WGA-02: galactic closure only. Shared tactical required_xml is unchanged.
    std::vector<std::string> paths;
    const auto add = [&](std::string_view folder, std::initializer_list<const char*> names) {
        for (const auto name : names) paths.push_back("data/xml/ai/" + std::string(folder) + "/" + name + ".xml");
    };
    add("players", {"basicempireplayer", "basicrebelplayer", "ai_player_underworld", "basicempirenogalacticai", "basicrebelnogalacticai", "ai_player_underworldstoryopponent"});
    add("templates", {"basicgenerictemplates", "basicempiretemplates", "basicrebeltemplates", "ai_templates_underworld"});
    add("goalfunctions", {"systemfunctions", "basicoffensivegalacticset", "basicdefensivegalacticset", "basicinfrastructuregalacticset", "basicinformationgalacticset", "ai_goalset_underworld_galactic", "ai_goalset_expansiongeneric_galactic"});
    add("goals", {"systemgoals", "offensivegalacticgoals", "defensivegalacticgoals", "infrastructuregalacticgoals", "informationgalacticgoals", "ai_goals_underworld_galactic", "ai_goals_expansiongeneric_galactic"});
    add("perceptualequations", {"basicgalacticequations", "offensivegalaticequations", "defensivegalacticequations", "infrastructuregalacticequations", "informationgalacticequations", "budgetingequations", "heroequations", "ai_equations_underworld_galactic", "ai_equations_underworld_budgeting", "ai_equations_expansiongeneric_galactic"});
    for (const auto name : {"difficultyadjustments", "gameconstants", "enum/aigoalcategorytype", "enum/gameobjectcategorytype", "enum/gameobjectpropertiestype"}) paths.push_back("data/xml/" + std::string(name) + ".xml");
    return paths;
}

namespace {
struct Vocabulary {
    std::map<std::string, gc::funding::CategoryId, std::less<>> categories;
    std::map<std::string, std::uint64_t, std::less<>> object_categories;
    std::map<std::string, std::uint64_t, std::less<>> object_properties;
};
core::Result<std::shared_ptr<const Vocabulary>> vocabulary(const LifecycleSetup& setup) {
    using Result = core::Result<std::shared_ptr<const Vocabulary>>;
    auto out = std::make_shared<Vocabulary>();
    out->categories = setup.categories;
    if (const auto* bytes = file(setup, "data/xml/enum/aigoalcategorytype.xml")) {
        auto parsed = enumeration<gc::funding::CategoryId>("goal categories", *bytes);
        if (!parsed) return Result::failure(parsed.error());
        out->categories = std::move(parsed).value();
    }
    if (const auto* bytes = file(setup, "data/xml/enum/gameobjectcategorytype.xml")) {
        auto parsed = enumeration<std::uint64_t>("object categories", *bytes);
        if (!parsed) return Result::failure(parsed.error());
        out->object_categories = std::move(parsed).value();
    }
    if (const auto* bytes = file(setup, "data/xml/enum/gameobjectpropertiestype.xml")) {
        auto parsed = enumeration<std::uint64_t>("object properties", *bytes);
        if (!parsed) return Result::failure(parsed.error());
        out->object_properties = std::move(parsed).value();
    }
    return Result::success(std::move(out));
}
ai::ConverterFunction make_converter(const LifecycleSetup& setup, std::shared_ptr<const Vocabulary> words) {
    return [&setup, words = std::move(words)](std::string_view converter_name, std::string_view value) -> std::optional<Number> {
        if (setup.converters) return setup.converters(converter_name, value);
        const auto name = ai::upper_case(converter_name);
        const auto entry = ai::upper_case(ai::trimmed(value));
        if (name == "AIGOALCATEGORYTYPE") {
            const auto found = words->categories.find(entry);
            return found == words->categories.end() ? std::nullopt : std::optional<Number>{Number(found->second)};
        }
        if (name == "DIFFICULTYLEVELTYPE") {
            if (entry == "EASY") return Number(0);
            if (entry == "NORMAL") return Number(1);
            if (entry == "HARD") return Number(2);
        }
        // Space equation files (OffensiveSpaceEquations in stock FoC and RaW, the Remake space files) carry this converter;
        // without it the equations that use it would be skipped. PE-38: the same values as the tactical loader.
        if (name == "HARDPOINTTYPE") {
            const auto found = hard_point_type_value(entry);
            return found ? std::optional<Number>{Number(static_cast<std::int64_t>(*found))} : std::nullopt;
        }
        if (name == "GAMEOBJECTCATEGORYTYPE" || name == "GAMEOBJECTPROPERTIESTYPE") {
            const auto& entries = name == "GAMEOBJECTCATEGORYTYPE" ? words->object_categories : words->object_properties;
            std::uint64_t bits{};
            for (const auto& part : ai::split_names(entry, "|")) {
                const auto found = entries.find(part);
                if (found == entries.end()) return std::nullopt;
                bits |= found->second;
            }
            return Number(std::bit_cast<std::int64_t>(bits));
        }
        return std::nullopt;
    };
}
} // namespace

std::vector<std::string> loadable_extra_xml(const LifecycleSetup& setup, const std::vector<std::string>& extras,
                                            std::vector<std::string>& skipped) {
    std::vector<std::string> accepted = setup.xml_paths.empty() ? required_xml() : setup.xml_paths;
    auto words = vocabulary(setup);
    if (!words) { for (const auto& path : extras) skipped.push_back(path + ": " + words.error().message); return {}; }
    const auto converter = make_converter(setup, std::move(words).value());
    std::erase_if(accepted, [](const std::string& path) { return path.find("/enum/") != std::string::npos; });
    if (extras.empty()) return {};
    auto initial = ai::load_ai_data_files(setup.xml, converter, accepted, ai::BadRecord::skip);
    if (!initial) { for (const auto& path : extras) skipped.push_back(path + ": " + initial.error().message); return {}; }
    std::vector<std::string> kept;
    std::vector<std::string> bad_records;
    for (const auto& path : extras) {
        // Record parsing has no cross-file dependencies. Equations need only prior names to retain
        // first-wins shadowing. AI-16: a record that does not parse costs only itself (load_data leaves it out again and
        // names it); transactional append prevents a file that fails as a whole leaking partial names.
        const auto checked = [&]() -> core::Result<void> {
            const auto at = setup.xml.find(path);
            if (at != setup.xml.end() && path.find("/perceptualequations/") != std::string::npos)
                return initial.value().equations.append({{path, at->second}}, converter, &bad_records);
            const std::map<std::string, std::string, std::less<>> single = at == setup.xml.end()
                ? std::map<std::string, std::string, std::less<>>{} : std::map<std::string, std::string, std::less<>>{{path, at->second}};
            auto loaded = ai::load_ai_data_files(single, converter, {path}, ai::BadRecord::skip);
            return loaded ? core::Result<void>::success() : core::Result<void>::failure(loaded.error());
        }();
        if (checked) kept.push_back(path);
        else skipped.push_back(path + ": " + checked.error().message);
    }
    return kept;
}

std::vector<std::string> include_mounted_ai_files(LifecycleSetup& setup) {
    // AI-16: keep initial first-wins bindings, then existing directory order and trial/skip policy.
    if (setup.xml_paths.empty()) setup.xml_paths = required_xml();
    std::vector<std::string> extras;
    const std::unordered_set<std::string_view> initial_paths(setup.xml_paths.begin(), setup.xml_paths.end());
    for (const auto folder : {"players", "perceptualequations", "goalfunctions", "goals", "templates"}) {
        const auto prefix = "data/xml/ai/" + std::string(folder) + "/";
        for (const auto& [path, bytes] : setup.xml) {
            static_cast<void>(bytes);
            if (path.starts_with(prefix) && path.ends_with(".xml")
                && !initial_paths.contains(path)) extras.push_back(path);
        }
    }
    std::vector<std::string> skipped;
    const auto kept = loadable_extra_xml(setup, extras, skipped);
    const std::unordered_set<std::string_view> retained(kept.begin(), kept.end());
    for (const auto& path : extras)
        if (!retained.contains(path)) setup.xml.erase(path);
    setup.xml_paths.insert(setup.xml_paths.end(), kept.begin(), kept.end());
    return skipped;
}

core::Result<ai::EquationSet> load_perception_equations(const std::map<std::string, std::string, std::less<>>& xml,
                                                         std::vector<std::string>& skipped) {
    using Result = core::Result<ai::EquationSet>;
    LifecycleSetup setup;
    setup.xml = xml;
    // An enum file that does not parse is skipped by name too: the equations that need its names are then left out below.
    for (const auto* path : {"data/xml/enum/aigoalcategorytype.xml", "data/xml/enum/gameobjectcategorytype.xml", "data/xml/enum/gameobjectpropertiestype.xml"}) {
        const auto at = setup.xml.find(path);
        if (at == setup.xml.end()) continue;
        LifecycleSetup alone;
        alone.xml.insert(*at);
        if (auto checked = vocabulary(alone); !checked) {
            skipped.push_back(at->first + ": " + checked.error().message);
            setup.xml.erase(at);
        }
    }
    auto words = vocabulary(setup);
    if (!words) return Result::failure(words.error());
    const auto converter = make_converter(setup, std::move(words).value());
    // The galaxy's own closure first, then the rest of the mounted directory in path order: the first definition of a
    // name wins, as for the galactic AI (AI-16). An equation or a whole file that does not parse is skipped by name, never fatal.
    std::vector<std::string> order;
    for (const auto& path : required_xml())
        if (path.find("/perceptualequations/") != std::string::npos && xml.contains(path)) order.push_back(path);
    const std::unordered_set<std::string_view> first(order.begin(), order.end());
    for (const auto& [path, bytes] : xml) {
        static_cast<void>(bytes);
        if (path.starts_with("data/xml/ai/perceptualequations/") && path.ends_with(".xml") && !first.contains(path)) order.push_back(path);
    }
    ai::EquationSet equations;
    for (const auto& path : order)
        if (auto added = equations.append({{path, xml.at(path)}}, converter, &skipped); !added) skipped.push_back(path + ": " + added.error().message);
    return Result::success(std::move(equations));
}

std::vector<std::string> unresolved_goal_equations(const ai::AiData& data, std::span<const PlayerSelection> selected) {
    std::vector<std::string> lines;
    for (const auto& record : data.rejected_records) lines.push_back("galactic AI record skipped: " + record);
    lines.insert(lines.end(), data.rejected_templates.begin(), data.rejected_templates.end());
    for (const auto& selection : selected) {
        const auto type = data.players.find(ai::upper_case(selection.player_type));
        if (type == data.players.end()) continue;
        for (const auto& set : type->second.function_sets) {
            const auto functions = data.function_sets.find(set);
            if (functions == data.function_sets.end()) continue;
            for (const auto& function : functions->second) {
                const auto goal = data.goals.find(function.goal);
                if (goal == data.goals.end() || goal->second.mode != "GALACTIC" || data.equations.find(function.function)) continue;
                lines.push_back("galactic AI selected goal equation is missing, function set skipped: player=" + std::to_string(selection.player)
                    + " player_type=" + selection.player_type + " function_set=" + set
                    + " goal=" + function.goal + " equation=" + function.function);
            }
        }
    }
    return lines;
}

core::Result<ai::AiData> load_data(const LifecycleSetup& setup) {
    using Result = core::Result<ai::AiData>;
    auto words = vocabulary(setup);
    if (!words) return Result::failure(words.error());
    auto categories = words.value()->categories;
    auto converter = make_converter(setup, std::move(words).value());
    auto paths = setup.xml_paths.empty() ? required_xml() : setup.xml_paths;
    // Enum records use the validated enum loader, rather than masquerading as AI records.
    std::erase_if(paths, [](const std::string& path) { return path.find("/enum/") != std::string::npos; });
    auto loaded = ai::load_ai_data_files(setup.xml, converter, paths, ai::BadRecord::skip);
    if (!loaded) return loaded;
    auto& data = loaded.value();
    data.goal_categories = std::move(categories);
    // AI-54: the original rejects a template that names an unknown category or equation and starts the game without it.
    const auto fault = [&data](const auto& entry) -> std::string {
        for (const auto& [category, equation] : entry.budget) {
            if (!data.goal_categories.contains(category) || !data.equations.find(equation)) return "unknown category/equation " + category + "/" + equation;
        }
        for (const auto& [category, allowance] : entry.tactical_allowances) {
            static_cast<void>(allowance);
            if (!data.goal_categories.contains(category)) return "unknown allowance category " + category;
        }
        for (const auto& equation : {entry.trigger, entry.untrigger}) if (!equation.empty() && !data.equations.find(equation)) return "unknown trigger " + equation;
        return {};
    };
    std::set<std::string, std::less<>> rejected;
    for (auto entry = data.templates.begin(); entry != data.templates.end();) {
        const auto why = fault(entry->second);
        if (why.empty()) { ++entry; continue; }
        data.rejected_templates.push_back("galactic AI template rejected: " + entry->first + " has " + why);
        rejected.insert(entry->first);
        entry = data.templates.erase(entry);
    }
    // A player type that lists a rejected template runs without it. A name no file defines stays a startup error.
    for (auto& [name, type] : data.players) std::erase_if(type.galactic_templates, [&](const std::string& entry) { return rejected.contains(entry); });
    return loaded;
}
} // namespace eawr::script::foc::galactic_ai
