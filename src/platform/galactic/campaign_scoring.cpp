#include "eawr/platform/campaign_scoring.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/platform/scoring_environment.hpp"
#include "eawr/script/authoritative/manifest_pins.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::platform {
namespace {
namespace lua = script::authoritative;
using Number = script::numeric::LuaNumber;
using Fixed = sim::math::Fixed;
using Void = core::Result<void>;
using Values = core::Result<lua::ValueList>;

constexpr std::uint32_t player_handle = 1, type_handle = 2, object_handle = 3, planet_handle = 4, planet_type_handle = 5;
constexpr std::uint64_t scoring_instance = 1;
// Bounded events per scheduler service, so a long campaign never meets the per-service
// instruction quota in one slice.
constexpr std::size_t events_per_service = 32;

core::Diagnostic error(std::string message) {
    return {.code = "EAWR-PLATFORM-SCORING", .message = std::move(message),
        .logical_path = {}, .line = {}, .column = {}, .source_id = {}};
}
lua::Value handle(const std::uint32_t kind, const std::uint64_t id) { return {lua::Handle{kind, id}}; }
Number numeric(const Fixed value) { return Number(value.raw()) / Number(Fixed::scale); }
lua::Value number(const Fixed value) { return lua::Value::number(numeric(value)); }
Values one(lua::Value value) { return Values::success({std::move(value)}); }
std::uint64_t id(const lua::ValueList& args) {
    const auto* value = args.empty() ? nullptr : std::get_if<lua::Handle>(&args.front().data);
    return value ? value->id : 0;
}
std::string upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

struct TypeFacts {
    std::string name;
    Fixed score, build, tactical;
    Number power;
};
// An object of a replayed event: a lost one, or the one a finished build made.
struct ObjectFacts { sim::galactic::PlayerId owner{}; sim::galactic::TypeId type{}; };
struct PlanetFacts { sim::galactic::PlanetId planet{}; sim::galactic::PlayerId owner{}; };

bool authored_boolean(const data::EffectiveObject& object, std::string_view tag, bool fallback) {
    if (const auto* field = object.value(tag)) {
        data::tag_trace::used(field->value);
        return data::retail::boolean(core::trim(field->value.raw_text)).value_or(fallback);
    }
    return fallback;
}
std::optional<Fixed> authored_fixed(const data::EffectiveObject& object, std::string_view tag) {
    const auto* field = object.value(tag);
    if (!field) return std::nullopt;
    data::tag_trace::used(field->value);
    if (auto parsed = Fixed::from_decimal(core::trim(field->value.raw_text))) return parsed.value();
    return std::nullopt;
}

// WBF-45/46: the scoring type's cost and combat metrics; the debug-build type defaults both
// to zero. Squadron combat power follows the authored team-size clamp.
std::map<sim::galactic::TypeId, TypeFacts> type_facts(const CampaignScoringSource& source) {
    std::map<sim::galactic::TypeId, TypeFacts> out;
    for (const auto& [type_id, name] : source.type_names) {
        const auto* type = source.types->find(name);
        TypeFacts facts{name, {}, type && type->build_cost_credits ? *type->build_cost_credits : Fixed{}, {}, Number(0)};
        if (auto object = source.catalog->resolve(name, data::Category::game_object)) {
            const auto& effective = object.value();
            facts.score = authored_fixed(effective, "Score_Cost_Credits").value_or(Fixed{});
            facts.power = numeric(authored_fixed(effective, "AI_Combat_Power").value_or(Fixed{}));
            if (const auto build = authored_fixed(effective, "Build_Cost_Credits")) facts.build = *build;
            facts.tactical = authored_fixed(effective, "Tactical_Build_Cost_Multiplayer").value_or(Fixed{});
            if (type && !type->squadron_units.empty()) {
                const auto member = source.catalog->resolve(type->squadron_units.front(), data::Category::game_object);
                if (member && authored_boolean(member.value(), "Create_Team", false)) {
                    auto maximum = Number(10); // verified debug-build type default (WBF-46)
                    if (const auto size = authored_fixed(effective, "Max_Squad_Size"); size && size->raw() % Fixed::scale == 0)
                        maximum = numeric(*size);
                    facts.power = facts.power * std::clamp(maximum / Number(type->squadron_units.size()), Number(0), Number(1));
                }
            }
        }
        out.emplace(type_id, std::move(facts));
    }
    return out;
}

struct Host final : ScoringLookups {
    std::optional<lua::ScriptScheduler> scheduler;
    std::map<sim::galactic::TypeId, TypeFacts> types;
    std::map<sim::galactic::PlayerId, std::string> factions;
    std::optional<sim::galactic::PlayerId> local_player;
    std::map<sim::galactic::PlanetId, std::string> planet_types;
    // Every declared game object by upper-case name (#6899): the campaign's own bound types keep their ids, a declared
    // type outside the campaign gets an id in the high half, which is never a campaign type id.
    std::map<std::string, std::uint64_t> declared;
    std::map<std::uint64_t, std::string> declared_names;
    ScoringEnvironment environment; // GlobalValue registry and the shared scoring names
    std::vector<ObjectFacts> objects;
    std::vector<PlanetFacts> planets;
    std::uint64_t sequence{};
    std::size_t queued{};
    std::string first_report; // what the script itself reported (L-60), for the owner of the outcome
    std::uint64_t report_count{};

    std::optional<std::uint64_t> object_type(const std::string& upper) const override {
        const auto found = declared.find(upper);
        if (found == declared.end()) return std::nullopt;
        return found->second;
    }
    std::optional<std::uint64_t> player_by_faction(const std::string& upper) const override {
        for (const auto& [player, faction] : factions)
            if (scoring_upper(faction) == upper) return player;
        return std::nullopt;
    }
    Void event(const std::uint64_t tick, std::string name, lua::ValueList args,
        const lua::ScriptEvent::Kind kind = lua::ScriptEvent::Kind::call) {
        return scheduler->submit_event({.key = {tick, lua::first_simulation_producer, 1, sequence++}, .target = scoring_instance,
            .kind = kind, .name = std::move(name), .arguments = std::move(args), .parameter = {}});
    }
    // L-60: a report of the script's own stops the failing handler call or thread and the script stays, as in a battle; any
    // other code is the host's failure. `call_failed`, when given, tells whether a handler call failed in this service.
    Void service(bool* call_failed = nullptr) {
        sim::InlineExecutor executor;
        lua::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
        const auto result = scheduler->service(executor, options);
        if (!result) return Void::failure(result.error());
        for (const auto& diagnostic : result.value().diagnostics) {
            const auto text = diagnostic.code + ": " + diagnostic.message;
            if (!is_scoring_script_report(diagnostic.code)) return Void::failure(error(text));
            if (report_count++ == 0) first_report = text;
            // thread < 0: a handler call, not a thread of the script. After a warning or a stand-in answer the call goes on.
            if (call_failed && diagnostic.thread < 0 && diagnostic.code != lua::codes::script_warning
                && diagnostic.code != lua::codes::unsupported_api) *call_failed = true;
        }
        for (const auto& command : result.value().commands) {
            // The scoring phase's one side effect is the GlobalValue registry, which the environment keeps
            // (the tactical fog policy a campaign end never reads included); refuse any other so a mod's
            // effect is never dropped silently.
            if (!environment.owns(command))
                return Void::failure(error("unsupported scoring-host side effect: " + command.verb));
            if (auto stored = environment.apply(command); !stored) return Void::failure(stored.error());
        }
        if (!result.value().removed_instances.empty())
            return Void::failure(error("the scoring script has ended" + (first_report.empty() ? std::string() : ": " + first_report)));
        return Void::success();
    }
    Void post(std::string name, lua::ValueList args) {
        if (auto posted = event(scheduler->completed_tick() + 1U, std::move(name), std::move(args)); !posted) return posted;
        if (++queued < events_per_service) return Void::success();
        queued = 0;
        return service();
    }
    Void flush() {
        queued = 0;
        return service();
    }
};

Void bind_host(Host& host) {
    auto& scheduler = *host.scheduler;
    const auto bind = [&](const std::string_view name, lua::Binding binding) { return scheduler.register_binding(name, std::move(binding)); };
    for (const auto name : {"_ScriptMessage", "_OuputDebug"}) {
        if (auto bound = bind(name, [](lua::BindingContext&, const lua::ValueList&) { return Values::success({}); }); !bound) return bound;
    }
    Host* state = &host;
    ScoringEnvironment::Handles handles;
    handles.type_kind = type_handle;
    handles.player_kind = player_handle;
    handles.mode = "Galactic";
    handles.lookups = state;
    if (host.local_player && host.factions.contains(*host.local_player)) handles.local_player = *host.local_player;
    if (auto bound = host.environment.bind(scheduler, std::move(handles)); !bound) return bound;
    if (auto bound = lua::register_string_compare(scheduler); !bound) return bound; // L-58
    const auto method = [&](const std::uint32_t kind, std::string_view name, lua::Binding binding) {
        return scheduler.register_method(kind, name, std::move(binding));
    };
    for (const auto kind : {player_handle, type_handle, object_handle, planet_handle, planet_type_handle}) {
        if (auto bound = method(kind, "Is_Valid", [](lua::BindingContext&, const lua::ValueList&) { return one(lua::Value{true}); }); !bound)
            return bound;
    }
    if (auto bound = method(player_handle, "Get_ID", [](lua::BindingContext&, const lua::ValueList& args) {
        return one(lua::Value::number(Number(id(args))));
    }); !bound) return bound;
    for (const auto name : {"Get_Name", "Get_Faction_Name"}) {
        if (auto bound = method(player_handle, name, [state](lua::BindingContext&, const lua::ValueList& args) {
            const auto found = state->factions.find(static_cast<sim::galactic::PlayerId>(id(args)));
            return one(lua::Value::text(found == state->factions.end() ? "NEUTRAL" : upper(found->second)));
        }); !bound) return bound;
    }
    for (const auto name : {"Get_Name", "Get_Score_Cost_Credits", "Get_Combat_Rating", "Get_Build_Cost", "Get_Tactical_Build_Cost"}) {
        if (auto bound = method(type_handle, name, [state, name](lua::BindingContext&, const lua::ValueList& args) {
            const auto found = state->types.find(id(args));
            // A type outside the mounted closure keeps the debug-build defaults (zero); a declared one keeps its name.
            static const TypeFacts unknown{"Unknown", {}, {}, {}, Number(0)};
            const auto declared = state->declared_names.find(id(args));
            const TypeFacts named{declared == state->declared_names.end() ? std::string("Unknown") : declared->second, {}, {}, {}, Number(0)};
            const auto& type = found != state->types.end() ? found->second
                : declared != state->declared_names.end() ? named : unknown;
            if (std::string_view(name) == "Get_Name") return one(lua::Value::text(type.name));
            if (std::string_view(name) == "Get_Combat_Rating") return one(lua::Value::number(type.power));
            const Fixed value = std::string_view(name) == "Get_Score_Cost_Credits" ? type.score
                : std::string_view(name) == "Get_Build_Cost" ? type.build : type.tactical;
            return one(number(value));
        }); !bound) return bound;
    }
    if (auto bound = method(planet_type_handle, "Get_Name", [state](lua::BindingContext&, const lua::ValueList& args) {
        const auto found = state->planet_types.find(id(args));
        return one(lua::Value::text(found == state->planet_types.end() ? "Unknown" : found->second));
    }); !bound) return bound;
    for (const auto name : {"Get_Owner", "Get_Game_Scoring_Type", "Get_Type"}) {
        if (auto bound = method(object_handle, name, [state, name](lua::BindingContext&, const lua::ValueList& args) {
            const auto index = id(args);
            if (index == 0 || index > state->objects.size()) return Values::failure(error("invalid scoring object handle"));
            const auto& object = state->objects[static_cast<std::size_t>(index - 1)];
            return one(std::string_view(name) == "Get_Owner" ? handle(player_handle, object.owner) : handle(type_handle, object.type));
        }); !bound) return bound;
    }
    for (const auto name : {"Get_Owner", "Get_Type"}) {
        if (auto bound = method(planet_handle, name, [state, name](lua::BindingContext&, const lua::ValueList& args) {
            const auto index = id(args);
            if (index == 0 || index > state->planets.size()) return Values::failure(error("invalid scoring planet handle"));
            const auto& planet = state->planets[static_cast<std::size_t>(index - 1)];
            return one(std::string_view(name) == "Get_Owner" ? handle(player_handle, planet.owner) : handle(planet_type_handle, planet.planet));
        }); !bound) return bound;
    }
    return Void::success();
}

} // namespace

core::Result<std::optional<CampaignScoringOutcome>> evaluate_campaign_scoring(
    const CampaignScoringSource& source, const sim::galactic::CampaignScoreLedger& ledger,
    const std::span<const CampaignScoringPlayer> players, const sim::galactic::PlayerId local, const std::uint64_t seed,
    const std::set<sim::galactic::TypeId>& built_without_object) {
    using Result = core::Result<std::optional<CampaignScoringOutcome>>;
    using Absent = std::optional<CampaignScoringOutcome>;
    if (!source.files || !source.catalog || !source.types)
        return Result::failure(error("campaign scoring source is incomplete"));
    // WGP-111: the module is the one the authored constants name, in the effective layering.
    const auto constants = data::load_document(*source.files, "data/xml/gameconstants.xml");
    if (!constants) return Result::success(Absent{});
    std::string module;
    for (const auto& child : constants.value().root.children) {
        if (child.name == "Game_Scoring_Script_Name") {
            data::tag_trace::used(child);
            module = core::trim(child.raw_text);
        }
    }
    if (module.empty()) return Result::success(Absent{});
    if (module.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
        return Result::failure(error("Game_Scoring_Script_Name is not a module name"));

    // ML-31/ML-38: every module of every directory the scheduler searches is pinned, not only the named one.
    lua::ModuleManifest manifest;
    const auto directories = lua::scoring_script_directories();
    if (auto pinned = lua::pin_script_directories(*source.files, directories, manifest); !pinned)
        return Result::failure(pinned.error());
    if (manifest.find("data/scripts/miscellaneous/" + module + ".lua") == nullptr)
        return Result::success(Absent{}); // named module is not authored
    // Own adapter only; every scoring equation remains in the mounted module. The control query
    // is the campaign (non-tactical) one: the galactic tables, WGP-97.
    const std::string adapter = "require(\"" + module + "\")\nEAWR_Result_Value = 0\n"
        "function EAWR_Query_Result(player, control)\n"
        "  EAWR_Result_Value = Get_Game_Stat_For_Control_ID(player, control, false)\nend\n";
    if (auto added = manifest.add("eawr/campaign_scoring_adapter.lua", adapter); !added) return Result::failure(added.error());
    auto created = lua::ScriptScheduler::create(
        {.seed = scoring_stream_seed(seed), .script_directories = lua::scoring_script_directories()}, std::move(manifest));
    if (!created) return Result::failure(created.error());

    Host host;
    host.scheduler.emplace(std::move(created).value());
    host.types = type_facts(source);
    host.planet_types = source.planet_types;
    for (const auto& row : players) host.factions[row.player] = row.faction;
    if (std::any_of(players.begin(), players.end(), [&](const CampaignScoringPlayer& row) { return row.player == local; })) host.local_player = local;
    {
        std::map<std::string, std::uint64_t> bound;
        for (const auto& [type_id, name] : source.type_names) bound.emplace(scoring_upper(name), type_id);
        std::uint64_t synthetic = std::uint64_t{1} << 63U;
        for (const auto& definition : source.catalog->definitions()) {
            if (definition.category != data::Category::game_object || !definition.active) continue;
            auto key = scoring_upper(definition.id);
            if (host.declared.contains(key)) continue;
            const auto known = bound.find(key);
            const auto handle_id = known != bound.end() ? known->second : synthetic++;
            host.declared.emplace(std::move(key), handle_id);
            host.declared_names.emplace(handle_id, definition.id);
        }
    }
    if (auto bound = bind_host(host); !bound) return Result::failure(bound.error());
    if (auto instance = host.scheduler->create_instance(scoring_instance, "eawr/campaign_scoring_adapter.lua"); !instance)
        return Result::failure(instance.error());
    for (const auto& [name, args] : std::vector<std::pair<std::string, lua::ValueList>>{
        {"Base_Definitions", {}}, {"Game_Mode_Starting_Event", {lua::Value::text("Galactic"), lua::Value::text(scoring_upper(source.campaign_name))}}}) {
        if (auto posted = host.event(1, name, args); !posted) return Result::failure(posted.error());
    }
    if (auto posted = host.event(1, "main", {}, lua::ScriptEvent::Kind::start_thread); !posted) return Result::failure(posted.error());
    if (auto initialized = host.service(); !initialized) return Result::failure(initialized.error());

    // WGP-99/98/101/102: replay the counters through the authored galactic event handlers.
    // The neutral player (id zero) stands in for the missing-id sentinel (WGP-104).
    // WGEP-132, WGP-104: a finished build passes the object it made, and its type only when it made none. The ledger counts
    // builds by the planet's owner (WGP-99), so that player is also the object's owner here.
    for (const auto& [key, count] : ledger.builds) {
        host.planets.push_back({key.planet, key.owner});
        const auto planet = handle(planet_handle, host.planets.size());
        auto built = handle(type_handle, key.type);
        if (!built_without_object.contains(key.type)) {
            host.objects.push_back({key.owner, key.type});
            built = handle(object_handle, host.objects.size());
        }
        for (std::uint64_t i = 0; i < count; ++i) {
            if (auto posted = host.post("Galactic_Production_End_Event", {planet, built}); !posted)
                return Result::failure(posted.error());
        }
    }
    for (const auto& [key, count] : ledger.deaths) {
        host.objects.push_back({key.owner, key.type});
        const auto victim = handle(object_handle, host.objects.size());
        for (std::uint64_t i = 0; i < count; ++i) {
            if (auto posted = host.post("Galactic_Unit_Destroyed_Event", {victim, handle(player_handle, key.killer)}); !posted)
                return Result::failure(posted.error());
        }
    }
    for (const auto& [key, count] : ledger.changes) {
        host.planets.push_back({key.planet, key.new_owner});
        const auto planet = handle(planet_handle, host.planets.size());
        for (std::uint64_t i = 0; i < count; ++i) {
            if (auto posted = host.post("Galactic_Planet_Faction_Change",
                {planet, handle(player_handle, key.new_owner), handle(player_handle, key.old_owner)}); !posted)
                return Result::failure(posted.error());
        }
    }
    for (const auto player : ledger.quits) {
        if (auto posted = host.post("Player_Quit_Event", {handle(player_handle, player)}); !posted) return Result::failure(posted.error());
    }
    if (auto flushed = host.flush(); !flushed) return Result::failure(flushed.error());

    // A control the script gives nothing for, or whose own call fails, has no value: never the previous control's.
    const auto query = [&](std::string_view control) -> core::Result<std::optional<lua::Value>> {
        using Out = core::Result<std::optional<lua::Value>>;
        if (auto posted = host.event(host.scheduler->completed_tick() + 1U, "EAWR_Query_Result",
            {handle(player_handle, local), lua::Value::text(std::string(control))}); !posted) return Out::failure(posted.error());
        bool failed = false;
        if (auto serviced = host.service(&failed); !serviced) return Out::failure(serviced.error());
        if (failed) return Out::success(std::nullopt);
        return host.scheduler->read_global(scoring_instance, "EAWR_Result_Value");
    };
    // WGP-97: a string title is a key; an absent or non-numeric efficiency stays absent.
    const auto efficiency = [&](std::string_view control) -> core::Result<std::optional<double>> {
        auto value = query(control);
        if (!value) return core::Result<std::optional<double>>::failure(value.error());
        if (const auto* numeric_value = value.value() ? std::get_if<Number>(&value.value()->data) : nullptr)
            return core::Result<std::optional<double>>::success(std::bit_cast<double>(numeric_value->repr));
        return core::Result<std::optional<double>>::success(std::nullopt);
    };
    CampaignScoringOutcome outcome;
    for (std::size_t index = 0; index < outcome.efficiencies.size(); ++index) {
        auto value = efficiency(campaign_scoring_controls[index]);
        if (!value) return Result::failure(value.error());
        outcome.efficiencies[index] = value.value();
    }
    auto title = query(campaign_scoring_controls.back());
    if (!title) return Result::failure(title.error());
    if (const auto* text = title.value() ? std::get_if<std::string>(&title.value()->data) : nullptr) outcome.title_key = *text;
    const bool answered = !outcome.title_key.empty()
        || std::any_of(outcome.efficiencies.begin(), outcome.efficiencies.end(), [](const auto& value) { return value.has_value(); });
    if (!answered && host.report_count != 0) return Result::failure(error(host.first_report));
    outcome.first_report = std::move(host.first_report);
    outcome.report_count = host.report_count;
    return Result::success(Absent{std::move(outcome)});
}

} // namespace eawr::platform
