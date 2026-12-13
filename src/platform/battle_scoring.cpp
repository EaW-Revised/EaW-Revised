#include "eawr/platform/battle_scoring.hpp"
#include "eawr/platform/scoring_environment.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"
#include <iomanip>
#include <limits>

#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/script/authoritative/manifest_pins.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/battle/start.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <sstream>
#include <utility>

namespace eawr::platform {
namespace {
namespace lua = script::authoritative;
using Number = script::numeric::LuaNumber;
using Fixed = sim::math::Fixed;
using Void = core::Result<void>;
using Values = core::Result<lua::ValueList>;
constexpr std::uint32_t player_handle = 1, type_handle = 2, loss_handle = 3, object_handle = 4;
constexpr std::uint64_t scoring_instance = 1;

core::Diagnostic error(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = "EAWR-VIEWER-SCORING";
    diagnostic.message = std::move(message);
    return diagnostic;
}
std::string trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return std::string(value);
}
lua::Value handle(const std::uint32_t kind, const std::uint64_t id) { return {lua::Handle{kind, id}}; }
Number numeric(const Fixed value) { return Number(value.raw()) / Number(Fixed::scale); }
lua::Value number(const Fixed value) { return lua::Value::number(numeric(value)); }
Values one(lua::Value value) { return Values::success({std::move(value)}); }
std::uint64_t id(const lua::ValueList& args) {
    const auto* value = args.empty() ? nullptr : std::get_if<lua::Handle>(&args.front().data);
    return value ? value->id : 0;
}
}

struct BattleScoring::Impl final : ScoringLookups {
    struct Type {
        std::string name;
        Fixed score, build, tactical;
        Number power;
        std::uint64_t categories{};
        std::uint64_t properties{};
        bool hero{};
        bool selectable{};
    };
    std::optional<lua::ScriptScheduler> scheduler;
    std::map<sim::tactical::TypeId, Type> types;
    // The declared type catalog (every game object the effective data declares), not only the battle's closure:
    // the scoring script looks types up by name before a battle has loaded any (Find_Object_Type).
    std::map<std::string, std::string> declared;          // upper-case name -> declared name
    std::map<sim::tactical::TypeId, std::string> declared_ids;
    std::map<std::string, std::uint64_t> categories;      // upper-case category name -> bit
    std::map<std::string, std::uint64_t> properties;      // upper-case property name -> bit
    // The completed tick's objects while a service of the scoring script runs (advance), null otherwise; never saved.
    const sim::tactical::TacticalSnapshot* live{};
    std::set<sim::tactical::PlayerId> reveals; // FogOfWar.Reveal_All(player) asked since the owner last took them
    // What the scoring script reported (script warnings and errors) since the owner last took it: the session goes on
    // (see service()). Bounded; the dropped count is reported with the next take.
    std::vector<lua::ScriptDiagnostic> reported;
    mutable bool engine_error{};
    std::uint64_t reported_dropped{};
    static constexpr std::size_t reported_limit = 64;
    std::optional<sim::tactical::PlayerId> local_player;
    // The shared scoring names (#6899) and GlobalValue: the scorer's own registry until the battle's AI host shares the
    // battle's one registry with it (share_globals, L-55); battle and AI state stay out of reach either way.
    ScoringEnvironment environment;
    std::map<sim::tactical::PlayerId, std::string> factions;
    std::set<sim::tactical::PlayerId> humans; // seats a person holds: Player.Is_Human (the setup, never script state)
    std::vector<sim::tactical::BattleLoss> losses;
    std::size_t delivered_losses{}, delivered_productions{};
    std::map<sim::tactical::PlayerId, bool> delivered_quits;
    sim::tactical::PlayerId neutral{};
    std::uint64_t sequence{}, pump_count{};
    lua::ModuleManifest manifest;
    std::string module, map;
    std::string mode{"Space"}; // Get_Game_Mode: the mode this scoring host runs for
    std::optional<bool> gate_write;

    Void event(const std::uint64_t tick, std::string name, lua::ValueList args,
        const lua::ScriptEvent::Kind kind = lua::ScriptEvent::Kind::call) {
        lua::ScriptEvent posted;
        posted.key = {tick, lua::first_simulation_producer, 1, sequence++};
        posted.target = scoring_instance; posted.kind = kind;
        posted.name = std::move(name); posted.arguments = std::move(args);
        return scheduler->submit_event(std::move(posted));
    }
    std::optional<std::uint64_t> object_type(const std::string& upper) const override {
        const auto found = declared.find(upper);
        if (found == declared.end()) return std::nullopt;
        return battle::type_id(found->second);
    }
    std::optional<std::uint64_t> player_by_faction(const std::string& upper) const override {
        for (const auto& [player, faction] : factions)
            if (scoring_upper(faction) == upper) return player;
        return std::nullopt;
    }
    bool hosts_live_objects() const override { return true; }
    // An engine function of the original failed in the scoring script (a Find_All_Objects_Of_Type without a usable filter):
    // retail drops the script, so service() ends the instance after the service that raised it (never saved: consumed there).
    void engine_function_failed() const noexcept override { engine_error = true; }
    std::optional<std::uint64_t> category_bit(const std::string& upper) const override {
        const auto found = categories.find(upper);
        return found == categories.end() ? std::nullopt : std::optional<std::uint64_t>(found->second);
    }
    std::optional<std::uint64_t> property_bit(const std::string& upper) const override {
        const auto found = properties.find(upper);
        return found == properties.end() ? std::nullopt : std::optional<std::uint64_t>(found->second);
    }
    // The completed tick's published instances (ascending identity), the rows the tactical AI host's world view lists.
    const sim::tactical::TacticalInstance* live_instance(const std::uint64_t entity) const {
        if (live == nullptr) return nullptr;
        const auto rows = live->instances();
        const auto found = std::lower_bound(rows.begin(), rows.end(), entity,
            [](const sim::tactical::TacticalInstance& row, const std::uint64_t value) { return row.entity_id < value; });
        return found != rows.end() && found->entity_id == entity ? &*found : nullptr;
    }
    std::optional<std::vector<std::uint64_t>> live_objects(const ObjectFilter& filter, std::uint64_t& visited) const override {
        visited = 0;
        if (live == nullptr) return std::nullopt;
        const auto unrestricted = [](const std::uint64_t bits) { return bits == ~std::uint64_t{}; };
        std::vector<std::uint64_t> out;
        const auto rows = live->instances();
        // RGC-113, L-59: newest first, as the original's object list is walked.
        for (auto next = rows.rbegin(); next != rows.rend(); ++next) {
            const auto& row = *next;
            ++visited;
            if (filter.player && row.owner != *filter.player) continue;
            if (filter.type && row.type_id != *filter.type) continue;
            if (unrestricted(filter.categories) && unrestricted(filter.properties)) { out.push_back(row.entity_id); continue; }
            // A type outside the battle's unit closure has no loaded tags: a tag filter never keeps it.
            const auto facts = types.find(row.type_id);
            if (facts == types.end()) continue;
            if (!unrestricted(filter.categories) && (facts->second.categories & filter.categories) == 0) continue;
            if (!unrestricted(filter.properties) && (facts->second.properties & filter.properties) == 0) continue;
            out.push_back(row.entity_id);
        }
        return out;
    }
    std::optional<std::string> declared_name(const sim::tactical::TypeId type) const {
        const auto found = declared_ids.find(type);
        if (found == declared_ids.end()) return std::nullopt;
        return found->second;
    }
    // The facts of a type of the battle's closure. A declared type outside it has no loaded cost or category tags, so
    // a fact question about it is refused (never a zero or false answer); only its name is known (declared_name).
    std::optional<Type> type_facts(const sim::tactical::TypeId type) const {
        if (const auto found = types.find(type); found != types.end()) return found->second;
        return std::nullopt;
    }
    // A report of the scoring script's own (it could not be mounted or started): the battle's script report, never a failure.
    void report(std::string message) {
        lua::ScriptDiagnostic note;
        note.code = std::string(lua::codes::script_error);
        note.message = "scoring script: " + std::move(message);
        note.instance = scoring_instance;
        if (reported.size() < reported_limit) reported.push_back(std::move(note));
        else ++reported_dropped;
    }
    // `seen`, when given, receives what this service reported (the results query judges its own call by it).
    Void service(std::vector<lua::ScriptDiagnostic>* seen = nullptr) {
        sim::InlineExecutor executor;
        lua::ServiceOptions options; options.host_paced = [](std::uint64_t) { return true; };
        const auto result = scheduler->service(executor, options);
        if (!result) return Void::failure(result.error());
        for (const auto& diagnostic : result.value().diagnostics) {
            if (reported.size() < reported_limit) reported.push_back(diagnostic);
            else ++reported_dropped;
            if (seen != nullptr) seen->push_back(diagnostic);
        }
        // L-60: after an engine function error the debug build drops the script itself (it leaves the script list); a Lua
        // runtime error only stops its thread. The instance ends here, so later events and results queries find no script.
        if (std::exchange(engine_error, false)) {
            const auto live = scheduler->instances();
            if (std::find(live.begin(), live.end(), scoring_instance) != live.end()) {
                if (auto removed = scheduler->remove_instance(scoring_instance); !removed) return Void::failure(removed.error());
                report("the script ended after an engine function error");
            }
        }
        if (const auto fatal = std::find_if(result.value().diagnostics.begin(), result.value().diagnostics.end(),
                [](const lua::ScriptDiagnostic& diagnostic) { return !is_scoring_script_report(diagnostic.code); });
            fatal != result.value().diagnostics.end())
            return Void::failure(error(fatal->code + ": " + fatal->message));
        for (const auto& command : result.value().commands) {
            if (command.verb == "scoring-suspend-ai" && command.arguments.size() == 1) {
                const auto* value = std::get_if<Number>(&command.arguments.front().data);
                if (value == nullptr) return Void::failure(error("scoring suspension is not numeric"));
                gate_write = *value > Number(0);
                continue;
            }
            if (command.verb == scoring_reveal_all_command && command.arguments.size() == 1) {
                // FogOfWar.Reveal_All(player): the owner of this scorer issues the battle command (take_reveals).
                if (const auto* player = std::get_if<lua::Handle>(&command.arguments.front().data); player != nullptr
                    && player->kind == player_handle && player->id <= std::numeric_limits<sim::tactical::PlayerId>::max()) {
                    reveals.insert(static_cast<sim::tactical::PlayerId>(player->id));
                    continue;
                }
            }
            if (!environment.owns(command))
                return Void::failure(error("unsupported scoring-host side effect: " + command.verb));
            if (auto stored = environment.apply(command); !stored) return Void::failure(stored.error());
        }
        // An error reported above stops that thread or handler call (the scheduler's own rule, as in the original) and the
        // battle goes on. A removed scoring instance (a quota fault, or the script's own end) answers results queries with
        // "the scoring script has ended".
        return Void::success();
    }
};

BattleScoring::BattleScoring(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
BattleScoring::~BattleScoring() = default;

bool is_scoring_creation_fault(const std::string_view code) noexcept { return lua::codes::is_script_content_fault(code); }

// Every report of the scoring script's own run (a warning, a script error, an API the host lacks, a quota) ends at most
// that script's thread or handler call: the debug build stops the thread on an error of its own and the battle goes on.
// Allow-list (FH-17, as the tactical AI host): any other code is the host's failure and fails the visit.
bool is_scoring_script_report(const std::string_view code) noexcept {
    namespace codes = lua::codes;
    return lua::codes::is_script_content_fault(code) || code == codes::invalid_request || code == codes::missing_api
        || code == codes::unsupported_api || code == codes::script_warning;
}

core::Result<std::optional<Fixed>> scoring_decimal(const std::string_view raw) {
    using Out = core::Result<std::optional<Fixed>>;
    if (data::retail::is_placeholder(raw)) return Out::success(std::nullopt);
    auto parsed = Fixed::from_decimal(trim(std::string(raw)));
    if (!parsed) return Out::failure(parsed.error());
    return Out::success(parsed.value());
}

core::Result<std::unique_ptr<BattleScoring>> BattleScoring::create(const vfs::Vfs& files,
    const data::Catalog& catalog, const units::UnitTables& tables,
    std::map<sim::tactical::PlayerId, std::string> factions, std::string map,
    std::optional<sim::tactical::PlayerId> local_player, std::set<sim::tactical::PlayerId> human_players) {
    using Result = core::Result<std::unique_ptr<BattleScoring>>;
    auto constants = data::load_document(files, "data/xml/gameconstants.xml");
    if (!constants) return Result::failure(constants.error());
    std::string module;
    for (const auto& child : constants.value().root.children) {
        if (child.name == "Game_Scoring_Script_Name") {
            data::tag_trace::used(child);
            module = trim(child.raw_text);
        }
    }
    // A scoring module the data does not name usably, or does not author, is a script that cannot load: it is reported (a
    // script report, never the battle's failure) and the battle runs without a scoring script, as it does for any script
    // the original cannot start (L-60: the error is reported, the script gives nothing, the game goes on).
    std::string unusable;
    if (module.empty() || module.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) {
        unusable = "Game_Scoring_Script_Name is absent or is not a module name";
        module.clear();
    }
    // ML-31/ML-38: every module of every directory the scheduler searches is pinned, not only the named one.
    lua::ModuleManifest manifest;
    const auto directories = lua::scoring_script_directories();
    if (auto pinned = lua::pin_script_directories(files, directories, manifest); !pinned) return Result::failure(pinned.error());
    // Own adapter only; every scoring equation remains in the mounted module. A module that is not authored fails at its
    // require inside the instance, which is reported like any other script that cannot load.
    const std::string adapter = (module.empty() ? std::string() : "require(\"" + module + "\")\n") + "EAWR_Result_Value = 0\n"
        "function EAWR_Query_Result(player, control)\n"
        "  EAWR_Result_Value = Get_Game_Stat_For_Control_ID(player, control, true)\nend\n";
    if (auto added = manifest.add("eawr/results_adapter.lua", adapter); !added) return Result::failure(added.error());
    auto state = std::make_unique<Impl>();
    state->manifest = std::move(manifest);
    state->module = std::move(module);
    if (!unusable.empty()) state->report(unusable);
    state->map = std::move(map);
    state->factions = std::move(factions);
    state->humans = std::move(human_players);
    state->local_player = local_player;
    state->mode = tables.domain == sim::tactical::BattleDomain::land ? "Land" : "Space"; // Get_Game_Mode: the battle's domain
    // Find_Object_Type answers from every declared game object, as the scoring phase of the original does.
    for (const auto& definition : catalog.definitions()) {
        if (definition.category != data::Category::game_object || !definition.active) continue;
        std::string key = definition.id;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (!state->declared.emplace(std::move(key), definition.id).second) continue;
        state->declared_ids.emplace(battle::type_id(definition.id), definition.id);
    }
    for (const auto& category : tables.categories) {
        std::string key = category.name;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        state->categories.emplace(std::move(key), category.value);
    }
    for (const auto& property : tables.properties) {
        std::string key = property.name;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        state->properties.emplace(std::move(key), property.value);
    }
    for (const auto& unit : tables.units) {
        // WBF-45/46: the debug-build type defaults cost and combat power to zero.
        Impl::Type type{unit.id, unit.score_cost_credits.value_or(Fixed{}), {},
            unit.production.build_cost_multiplayer.value_or(Fixed{}), numeric(unit.score_combat_power.value_or(Fixed{})),
            unit.category_bits, unit.property_bits, false, unit.selectable};
        {
            // A squadron's hero flag and categories follow its first craft (the tactical AI's reading of the same facts).
            const auto* body = unit.members.empty() || unit.members.front().craft_index >= tables.units.size()
                ? &unit : &tables.units[unit.members.front().craft_index];
            type.hero = body->named_hero || body->special_weapon_in_space;
            if (!unit.members.empty()) {
                // PL-13: a type with squadron units takes the union of its craft's categories and properties.
                type.categories = 0;
                type.properties = 0;
                for (const auto& member : unit.members) {
                    if (member.craft_index >= tables.units.size()) continue;
                    type.categories |= tables.units[member.craft_index].category_bits;
                    type.properties |= tables.units[member.craft_index].property_bits;
                }
            }
        }
        if (unit.kind == units::UnitKind::squadron && !unit.members.empty()) {
            const auto member = catalog.resolve(unit.members.front().craft, data::Category::game_object);
            if (!member) return Result::failure(member.error());
            bool create_team = false; // WBF-46: verified debug-build type default.
            if (const auto* field = member.value().value("Create_Team")) {
                data::tag_trace::used(field->value);
                auto flag = trim(field->value.raw_text);
                std::transform(flag.begin(), flag.end(), flag.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (flag == "true" || flag == "yes" || flag == "1") create_team = true;
                else if (flag != "false" && flag != "no" && flag != "0")
                    return Result::failure(error("scoring Create_Team is not a boolean"));
            }
            if (create_team) {
                // WBF-46: only a team-creating first member activates the authored size clamp.
                auto maximum = Number(10); // verified debug-build type default
                const auto object = catalog.resolve(unit.id, data::Category::game_object);
                if (!object) return Result::failure(object.error());
                // PR-C1/C2: an empty or TBD value skips the key; the default stays.
                if (const auto* field = object.value().value("Max_Squad_Size")) {
                    data::tag_trace::used(field->value);
                    const auto parsed = scoring_decimal(field->value.raw_text);
                    if (!parsed) return Result::failure(parsed.error());
                    if (parsed.value() && parsed.value()->raw() % Fixed::scale != 0)
                        return Result::failure(error("scoring Max_Squad_Size is not an integer"));
                    if (parsed.value()) maximum = numeric(*parsed.value());
                }
                type.power = type.power * std::clamp(maximum / Number(unit.members.size()), Number(0), Number(1));
            }
        }
        if (auto object = catalog.resolve(unit.id, data::Category::game_object)) {
            // PR-C1/C2: an empty or TBD Build_Cost_Credits (AaW authors <Build_Cost_Credits /> on six
            // types) skips the key, so the debug-build default of zero stays (WBF-45).
            if (const auto* build = object.value().value("Build_Cost_Credits")) {
                data::tag_trace::used(build->value);
                const auto parsed = scoring_decimal(build->value.raw_text);
                if (!parsed) return Result::failure(parsed.error());
                if (parsed.value()) type.build = *parsed.value();
            }
        }
        state->types.emplace(battle::type_id(unit.id), std::move(type));
    }
    return initialize(std::move(state));
}

core::Result<std::unique_ptr<BattleScoring>> BattleScoring::from_scripts(
    lua::ModuleManifest manifest, std::string module, std::string map) {
    auto state = std::make_unique<Impl>();
    state->manifest = std::move(manifest);
    state->module = std::move(module);
    state->map = std::move(map);
    const std::string adapter = "require(\"" + state->module + "\")\nEAWR_Result_Value = 0\n"
        "function EAWR_Query_Result(player, control)\n"
        "EAWR_Result_Value = Get_Game_Stat_For_Control_ID(player, control, true) end\n";
    if (auto added = state->manifest.add("eawr/results_adapter.lua", adapter); !added)
        return core::Result<std::unique_ptr<BattleScoring>>::failure(added.error());
    return initialize(std::move(state));
}

core::Result<std::unique_ptr<BattleScoring>> BattleScoring::fresh(const bool keep_local_player) const {
    auto state = std::make_unique<Impl>();
    state->manifest = impl_->manifest;
    state->module = impl_->module;
    state->map = impl_->map;
    state->types = impl_->types;
    state->factions = impl_->factions;
    state->humans = impl_->humans;
    state->declared = impl_->declared;
    state->declared_ids = impl_->declared_ids;
    state->categories = impl_->categories;
    state->properties = impl_->properties;
    state->mode = impl_->mode;
    // The local seat is a per-peer value, never a sim input: a copy that feeds the hashed AI host (script_state_hash)
    // sees no local player on any peer. Only the presentation (results) copy keeps it.
    if (keep_local_player) state->local_player = impl_->local_player;
    return initialize(std::move(state));
}

core::Result<std::unique_ptr<BattleScoring>> BattleScoring::initialize(std::unique_ptr<Impl> state) {
    using Result = core::Result<std::unique_ptr<BattleScoring>>;
    auto created = lua::ScriptScheduler::create({.script_directories = lua::scoring_script_directories()}, state->manifest);
    if (!created) return Result::failure(created.error());
    state->scheduler.emplace(std::move(created).value());
    Impl* host = state.get();
    auto& scheduler = *state->scheduler;
    const auto bind = [&](const std::string_view name, lua::Binding binding) { return scheduler.register_binding(name, std::move(binding)); };
    for (const auto name : {"_ScriptMessage", "_OuputDebug"}) {
        auto bound = bind(name, [](lua::BindingContext&, const lua::ValueList&) { return Values::success({}); });
        if (!bound) return Result::failure(bound.error());
    }
    if (auto bound = bind("Suspend_AI", [](lua::BindingContext& context, const lua::ValueList& args) {
        if (args.size() != 1 || !std::holds_alternative<Number>(args[0].data))
            return Values::failure(error("Suspend_AI expects one number"));
        context.issue_command("scoring-suspend-ai", args);
        return Values::success({});
    }); !bound) return Result::failure(bound.error());
    // The scoring phase runs in the game's Lua environment: types by name, players, GlobalValue, the game mode.
    ScoringEnvironment::Handles handles;
    handles.type_kind = type_handle;
    handles.player_kind = player_handle;
    handles.object_kind = object_handle;
    handles.mode = state->mode;
    handles.lookups = host;
    if (host->local_player && host->factions.contains(*host->local_player)) handles.local_player = *host->local_player;
    if (auto bound = host->environment.bind(scheduler, std::move(handles)); !bound) return Result::failure(bound.error());
    if (auto bound = bind("StringCompare", [](lua::BindingContext&, const lua::ValueList& args) {
        if (args.size() != 2) return Values::failure(error("StringCompare expects two strings"));
        const auto* left = std::get_if<std::string>(&args[0].data);
        const auto* right = std::get_if<std::string>(&args[1].data);
        return one(lua::Value{left && right && *left == *right});
    }); !bound) return Result::failure(bound.error());
    const auto method = [&](const std::uint32_t kind, std::string_view name, lua::Binding binding) {
        return scheduler.register_method(kind, name, std::move(binding));
    };
    for (const auto kind : {player_handle, type_handle, loss_handle}) {
        if (auto bound = method(kind, "Is_Valid", [](lua::BindingContext&, const lua::ValueList&) { return one(lua::Value{true}); }); !bound)
            return Result::failure(bound.error());
    }
    if (auto bound = method(player_handle, "Get_ID", [](lua::BindingContext&, const lua::ValueList& args) {
        return one(lua::Value::number(Number(id(args))));
    }); !bound) return Result::failure(bound.error());
    if (auto bound = method(player_handle, "Is_Human", [host](lua::BindingContext&, const lua::ValueList& args) {
        return one(lua::Value{host->humans.contains(static_cast<sim::tactical::PlayerId>(id(args)))});
    }); !bound) return Result::failure(bound.error());
    for (const auto name : {"Get_Name", "Get_Faction_Name"}) {
        if (auto bound = method(player_handle, name, [host](lua::BindingContext&, const lua::ValueList& args) {
            const auto found = host->factions.find(static_cast<sim::tactical::PlayerId>(id(args)));
            std::string faction = found == host->factions.end() ? "NEUTRAL" : found->second;
            std::transform(faction.begin(), faction.end(), faction.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            return one(lua::Value::text(std::move(faction)));
        }); !bound) return Result::failure(bound.error());
    }
    for (const auto name : {"Get_Name", "Get_Score_Cost_Credits", "Get_Combat_Rating", "Get_Build_Cost", "Get_Tactical_Build_Cost", "Is_Hero"}) {
        if (auto bound = method(type_handle, name, [host, name](lua::BindingContext&, const lua::ValueList& args) {
            const auto type_id_value = static_cast<sim::tactical::TypeId>(id(args));
            if (std::string_view(name) == "Get_Name") {
                // Debug build (GameScoring state): a type answers its name in upper case, as the game objects list it.
                if (const auto declared = host->declared_name(type_id_value)) return one(lua::Value::text(scoring_upper(*declared)));
                return Values::failure(error("scoring type is not a declared object type"));
            }
            const auto facts = host->type_facts(type_id_value);
            if (!facts) return Values::failure(error(std::string(name) + ": the type is not in the battle's unit closure (no loaded facts)"));
            const auto& type = *facts;
            if (std::string_view(name) == "Is_Hero") return one(lua::Value{type.hero});
            if (std::string_view(name) == "Get_Combat_Rating") return one(lua::Value::number(type.power));
            const Fixed value = std::string_view(name) == "Get_Score_Cost_Credits" ? type.score
                : std::string_view(name) == "Get_Build_Cost" ? type.build : type.tactical;
            return one(number(value));
        }); !bound) return Result::failure(bound.error());
    }
    // The destroyed object: its category test reads the type's category mask (an authored `A|B` name list tests any overlap).
    if (auto bound = method(loss_handle, "Is_Category", [host](lua::BindingContext&, const lua::ValueList& args) {
        const auto index = id(args);
        const auto* names = args.size() == 2 ? std::get_if<std::string>(&args[1].data) : nullptr;
        if (index == 0 || index > host->losses.size()) return Values::failure(error("invalid scoring loss handle"));
        if (names == nullptr) return Values::failure(error("Is_Category expects a category name"));
        std::uint64_t requested{};
        std::istringstream parts(*names);
        for (std::string part; std::getline(parts, part, '|');) {
            part = trim(part);
            std::transform(part.begin(), part.end(), part.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            const auto bit = host->categories.find(part);
            if (bit == host->categories.end()) return Values::failure(error("unknown category " + part));
            requested |= bit->second;
        }
        const auto facts = host->type_facts(host->losses[static_cast<std::size_t>(index - 1)].type);
        return one(lua::Value{facts && (facts->categories & requested) != 0});
    }); !bound) return Result::failure(bound.error());
    for (const auto name : {"Get_Owner", "Get_Game_Scoring_Type", "Get_Type"}) {
        if (auto bound = method(loss_handle, name, [host, name](lua::BindingContext&, const lua::ValueList& args) {
            const auto index = id(args);
            if (index == 0 || index > host->losses.size()) return Values::failure(error("invalid scoring loss handle"));
            const auto& loss = host->losses[static_cast<std::size_t>(index - 1)];
            return one(std::string_view(name) == "Get_Owner" ? handle(player_handle, loss.owner) : handle(type_handle, loss.type));
        }); !bound) return Result::failure(bound.error());
    }
    // The battle's objects the scoring script lists (Find_All_Objects_Of_Type): validity, type, owner and the SELECTABLE
    // behaviour of the completed tick's instance. A handle whose object is gone answers false for Is_Valid and nothing
    // for the rest, as the tactical AI host's object wrappers do (WSU-21).
    if (auto bound = method(object_handle, "Is_Valid", [host](lua::BindingContext&, const lua::ValueList& args) {
        return one(lua::Value{host->live_instance(id(args)) != nullptr});
    }); !bound) return Result::failure(bound.error());
    if (auto bound = method(object_handle, "Get_Type", [host](lua::BindingContext&, const lua::ValueList& args) {
        const auto* row = host->live_instance(id(args));
        return row == nullptr ? Values::success({}) : one(handle(type_handle, row->type_id));
    }); !bound) return Result::failure(bound.error());
    if (auto bound = method(object_handle, "Get_Owner", [host](lua::BindingContext&, const lua::ValueList& args) {
        const auto* row = host->live_instance(id(args));
        return row == nullptr ? Values::success({}) : one(handle(player_handle, row->owner));
    }); !bound) return Result::failure(bound.error());
    if (auto bound = method(object_handle, "Is_Selectable", [host](lua::BindingContext&, const lua::ValueList& args) {
        const auto* row = host->live_instance(id(args));
        if (row == nullptr) return Values::success({});
        const auto facts = host->types.find(row->type_id);
        return one(lua::Value{facts != host->types.end() && facts->second.selectable});
    }); !bound) return Result::failure(bound.error());
    // A module that cannot be mounted (not authored, a script error at its top level, a refused precompiled chunk) is a
    // script that does not start: the error is reported, the battle runs without a scoring script (L-60; owner rule
    // 12-08: never stricter than the original, and never a failed battle start or session).
    if (auto instance = scheduler.create_instance(scoring_instance, "eawr/results_adapter.lua"); !instance) {
        // Only the script's own faults (FH-17 allow-list): a host refusal, an allocation failure (0209) or any other code
        // fails the battle start as before.
        if (!is_scoring_creation_fault(instance.error().code)) return Result::failure(instance.error());
        state->report(core::format_diagnostic(instance.error()));
        return Result::success(std::unique_ptr<BattleScoring>(new BattleScoring(std::move(state))));
    }
    if (auto posted = state->event(1, "Base_Definitions", {}); !posted) return Result::failure(posted.error());
    if (auto posted = state->event(1, "main", {}, lua::ScriptEvent::Kind::start_thread); !posted) return Result::failure(posted.error());
    if (auto posted = state->event(1, "Game_Mode_Starting_Event",
        {lua::Value::text(state->mode), lua::Value::text(state->map)}); !posted) return Result::failure(posted.error());
    if (auto initialized = state->service(); !initialized) return Result::failure(initialized.error());
    return Result::success(std::unique_ptr<BattleScoring>(new BattleScoring(std::move(state))));
}

Void BattleScoring::observe(const sim::tactical::TacticalSnapshot& snapshot) {
    return advance(snapshot, snapshot.completed_tick() + 1U);
}

core::Result<std::optional<bool>> BattleScoring::visit(const sim::tactical::TacticalSnapshot& snapshot) {
    // The definitions/start coroutine occupies tick 1; visit 1 precedes world tick 0.
    auto result = advance(snapshot, impl_->scheduler->completed_tick() + 1U);
    if (!result) return core::Result<std::optional<bool>>::failure(result.error());
    const auto write = impl_->gate_write;
    impl_->gate_write.reset();
    return core::Result<std::optional<bool>>::success(write);
}

Void BattleScoring::advance(const sim::tactical::TacticalSnapshot& snapshot, const std::uint64_t target) {
    auto& state = *impl_;
    // The objects Find_All_Objects_Of_Type lists are the ones of this snapshot, for every service of this visit.
    struct LiveScope {
        Impl& impl;
        LiveScope(Impl& target_impl, const sim::tactical::TacticalSnapshot& snapshot_in) : impl(target_impl) { impl.live = &snapshot_in; }
        ~LiveScope() { impl.live = nullptr; }
    } live_scope(state, snapshot);
    for (const auto& player : snapshot.players()) if (player.neutral) state.neutral = player.player_id;
    const auto alive = [&] {
        const auto live = state.scheduler->instances();
        return std::find(live.begin(), live.end(), scoring_instance) != live.end();
    };
    const auto losses = snapshot.losses();
    if (losses.size() < state.delivered_losses || losses.size() < state.losses.size())
        return Void::failure(error("scoring journal moved backwards"));
    // Append only the new tail during ordinary visits. Loading clears the cache;
    // the first restored visit rebuilds it once from the authoritative snapshot.
    state.losses.insert(state.losses.end(), losses.begin() + static_cast<std::ptrdiff_t>(state.losses.size()), losses.end());
    while (state.scheduler->completed_tick() < target) {
        if (!alive()) {
            // The scoring script has ended: only the scheduler's clock moves on.
            if (auto serviced = state.service(); !serviced) return serviced;
            continue;
        }
        const auto script_tick = state.scheduler->completed_tick() + 1U;
        const auto world_tick = script_tick - 2U;
        while (state.delivered_losses < state.losses.size() && state.losses[state.delivered_losses].tick <= world_tick) {
            const auto index = state.delivered_losses++;
            const auto& loss = state.losses[index];
            const auto killer = loss.killer != 0 ? loss.killer : state.neutral;
            for (std::uint64_t count = 0; count < loss.count; ++count) {
                if (auto posted = state.event(script_tick, "Tactical_Unit_Destroyed_Event",
                    {handle(loss_handle, index + 1U), handle(player_handle, killer)}); !posted) return posted;
            }
        }
        const auto productions = snapshot.productions();
        while (state.delivered_productions < productions.size() && productions[state.delivered_productions].tick <= world_tick) {
            const auto& production = productions[state.delivered_productions++];
            if (auto posted = state.event(script_tick, "Tactical_Production_End_Event",
                {handle(type_handle, production.type), handle(player_handle, production.owner), lua::Value{}}); !posted) return posted;
        }
        for (const auto& quit : snapshot.quits()) {
            if (quit.tick > world_tick || state.delivered_quits.contains(quit.player)) continue;
            if (auto posted = state.event(script_tick, "Player_Quit_Event", {handle(player_handle, quit.player)}); !posted) return posted;
            state.delivered_quits.emplace(quit.player, true);
        }
        // FC-76 / FSC-77: reread authored globals every visit. An absent stamp
        // admits immediately; equality does not. Stamp follows the completed pump.
        const auto rate = state.scheduler->read_global(scoring_instance, "ServiceRate");
        const auto last = state.scheduler->read_global(scoring_instance, "LastService");
        if (!rate || !last) return Void::failure(error("cannot read scoring service globals"));
        const auto* period = rate.value() ? std::get_if<Number>(&rate.value()->data) : nullptr;
        const auto* stamp = last.value() ? std::get_if<Number>(&last.value()->data) : nullptr;
        const auto now = script::foc::scoring_seconds(script_tick - 1U);
        if (period && (!stamp || now - *stamp > *period)) {
            if (auto posted = state.event(script_tick, {}, {}, lua::ScriptEvent::Kind::pump); !posted) return posted;
            lua::ScriptEvent write;
            write.key = {script_tick, lua::first_simulation_producer, 1, state.sequence++};
            write.target = scoring_instance; write.kind = lua::ScriptEvent::Kind::assign;
            write.name = "LastService"; write.parameter = lua::Value::number(now);
            if (auto posted = state.scheduler->submit_event(std::move(write)); !posted) return posted;
            ++state.pump_count;
        }
        if (auto serviced = state.service(); !serviced) return serviced;
    }
    return Void::success();
}

core::Result<std::string> BattleScoring::query(const sim::tactical::PlayerId player, const std::string_view control) {
    using Result = core::Result<std::string>;
    auto& state = *impl_;
    if (const auto live = state.scheduler->instances(); std::find(live.begin(), live.end(), scoring_instance) == live.end())
        return Result::failure(error("the scoring script has ended"));
    if (auto posted = state.event(state.scheduler->completed_tick() + 1U, "EAWR_Query_Result",
        {handle(player_handle, player), lua::Value::text(std::string(control))}); !posted) return Result::failure(posted.error());
    // The value is only ever the answer of this call: when the call itself failed (a script error of its own, or the script
    // dropped out) no number is shown, never the previous control's. Warnings and stand-in answers (the call goes on) do
    // not fail it. What retail's results screen shows for a failed results call was not run on the rig (L-60).
    std::vector<lua::ScriptDiagnostic> seen;
    if (auto serviced = state.service(&seen); !serviced) return Result::failure(serviced.error());
    for (const auto& diagnostic : seen) // thread < 0: the handler call of this query, not another thread of the script
        if (diagnostic.thread < 0 && diagnostic.code != lua::codes::script_warning && diagnostic.code != lua::codes::unsupported_api)
            return Result::failure(error("the scoring script's results call failed: " + diagnostic.code + ": " + diagnostic.message));
    if (const auto live = state.scheduler->instances(); std::find(live.begin(), live.end(), scoring_instance) == live.end())
        return Result::failure(error("the scoring script has ended"));
    const auto value = state.scheduler->read_global(scoring_instance, "EAWR_Result_Value");
    if (!value) return Result::failure(value.error());
    if (value.value()) {
        if (const auto* text = std::get_if<std::string>(&value.value()->data)) return Result::success(*text);
        if (const auto* numeric = std::get_if<Number>(&value.value()->data)) {
            // Presentation conversion of the existing binary64 profile; no sim arithmetic.
            std::ostringstream output;
            output << std::bit_cast<double>(numeric->repr);
            return Result::success(output.str());
        }
    }
    return Result::failure(error("mounted scoring query returned no number or text"));
}

core::Result<std::string> BattleScoring::save() {
    auto saved = impl_->scheduler->save();
    if (!saved) return core::Result<std::string>::failure(saved.error());
    std::ostringstream out;
    out << "scoring-v3 " << impl_->sequence << ' ' << impl_->pump_count << ' '
        << impl_->delivered_losses << ' ' << impl_->delivered_productions << ' '
        << impl_->neutral << ' ' << (impl_->gate_write ? int(*impl_->gate_write) : -1)
        << ' ' << impl_->delivered_quits.size();
    for (const auto& [player, ignored] : impl_->delivered_quits) { static_cast<void>(ignored); out << ' ' << player; }
    impl_->environment.write(out);
    out << ' ' << std::quoted(saved.value());
    return core::Result<std::string>::success(out.str());
}

Void BattleScoring::load(const std::string_view bytes) {
    std::istringstream in{std::string(bytes)};
    std::string version, scheduler;
    std::uint64_t sequence{}, pumps{}, losses{}, productions{}, count{};
    int gate_write{};
    sim::tactical::PlayerId neutral{};
    if (!(in >> version >> sequence >> pumps >> losses >> productions >> neutral >> gate_write >> count)
        || version != "scoring-v3" || gate_write < -1 || gate_write > 1 || count > bytes.size()
        || count > std::numeric_limits<sim::tactical::PlayerId>::max())
        return Void::failure(error("invalid scoring continuation"));
    std::map<sim::tactical::PlayerId, bool> quits;
    for (std::uint64_t i = 0; i < count; ++i) {
        sim::tactical::PlayerId player{};
        if (!(in >> player) || !quits.emplace(player, true).second) return Void::failure(error("invalid scoring quit cursor"));
    }
    auto globals = ScoringEnvironment::read(in, bytes.size());
    if (!globals) return Void::failure(globals.error());
    // L-55: a shared scorer's GlobalValues are in the battle's registry, saved by its owner; a continuation that holds
    // its own registry belongs to an unshared scorer.
    if (impl_->environment.shared() && !globals.value().empty())
        return Void::failure(error("scoring continuation keeps its own GlobalValue registry in a shared battle"));
    if (!(in >> std::quoted(scheduler)) || !(in >> std::ws).eof()) return Void::failure(error("invalid scoring scheduler bytes"));
    if (auto loaded = impl_->scheduler->load(scheduler); !loaded) return loaded;
    impl_->environment.replace(std::move(globals).value());
    impl_->sequence = sequence; impl_->pump_count = pumps;
    impl_->delivered_losses = static_cast<std::size_t>(losses);
    impl_->delivered_productions = static_cast<std::size_t>(productions);
    impl_->neutral = neutral; impl_->delivered_quits = std::move(quits);
    impl_->engine_error = false;
    impl_->losses.clear(); impl_->gate_write = gate_write < 0 ? std::nullopt : std::optional<bool>(gate_write != 0);
    return Void::success();
}

std::vector<lua::ScriptCommand> BattleScoring::share_globals(lua::GlobalValueReader reader) {
    return impl_->environment.share(std::move(reader));
}
std::vector<lua::ScriptCommand> BattleScoring::take_global_writes() { return impl_->environment.take_writes(); }
std::vector<script::authoritative::ScriptDiagnostic> BattleScoring::take_diagnostics() {
    auto out = std::exchange(impl_->reported, {});
    if (impl_->reported_dropped != 0) {
        lua::ScriptDiagnostic note;
        note.code = std::string(lua::codes::script_warning);
        note.message = "scoring script: " + std::to_string(impl_->reported_dropped) + " further reports were dropped";
        note.tick = out.empty() ? 0 : out.back().tick;
        out.push_back(std::move(note));
        impl_->reported_dropped = 0;
    }
    return out;
}
std::vector<sim::tactical::PlayerId> BattleScoring::take_reveals() {
    std::vector<sim::tactical::PlayerId> out(impl_->reveals.begin(), impl_->reveals.end());
    impl_->reveals.clear();
    return out;
}

std::uint64_t BattleScoring::pumps() const noexcept { return impl_->pump_count; }
double BattleScoring::combat_rating(const sim::tactical::TypeId type) const noexcept {
    const auto found = impl_->types.find(type);
    return found == impl_->types.end() ? 0.0 : std::bit_cast<double>(found->second.power.repr);
}
} // namespace eawr::platform
