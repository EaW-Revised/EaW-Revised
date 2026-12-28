#include "eawr/platform/scoring_environment.hpp"

#include "../script/foc/game_random.hpp"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <istream>
#include <memory>
#include <ostream>
#include <string_view>
#include <utility>
#include <variant>

namespace eawr::platform {
namespace {
namespace lua = script::authoritative;
using Number = script::numeric::LuaNumber;
using Values = core::Result<lua::ValueList>;
using Void = core::Result<void>;

core::Diagnostic error(std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = "EAWR-VIEWER-SCORING";
    diagnostic.message = std::move(message);
    return diagnostic;
}
Values nothing() { return Values::success({}); }
Values one(lua::Value value) { return Values::success({std::move(value)}); }

// A call the scoring phase cannot answer: it fails by name. Kept out of the scan's registrar list on purpose.
Void refuse_one(lua::ScriptScheduler& scheduler, const std::string_view name) {
    const std::string call(name);
    return scheduler.register_binding(name, [call](lua::BindingContext&, const lua::ValueList&) {
        return Values::failure(error("the scoring host does not provide " + call));
    });
}
} // namespace

std::string scoring_upper(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

Void ScoringEnvironment::bind(lua::ScriptScheduler& scheduler, Handles handles) {
    const auto shared = std::make_shared<Handles>(std::move(handles));
    const auto bind_one = [&](const std::string_view name, lua::Binding binding) {
        return scheduler.register_binding(name, std::move(binding));
    };
    // GlobalValue.Get/Set: any key; a write is staged and committed by apply() after the service. Shared (L-55): the
    // game's registry, after this host's writes its owner has not committed yet.
    if (auto bound = lua::register_shared_global_values(scheduler, [this](const std::string& key) -> std::optional<lua::Value> {
        if (shared_) {
            if (const auto staged = staged_values_.find(key); staged != staged_values_.end()) return staged->second;
            return shared_(key);
        }
        const auto found = globals_.find(key);
        if (found == globals_.end()) return std::nullopt;
        return found->second;
    }); !bound) return bound;
    if (auto bound = bind_one("Find_Object_Type", [shared](lua::BindingContext&, const lua::ValueList& args) {
        const auto* name = args.size() == 1 ? std::get_if<std::string>(&args[0].data) : nullptr;
        if (name == nullptr) return Values::failure(error("Find_Object_Type expects a name"));
        // An undeclared name is nil, as in the game: the caller tests the result.
        const auto found = shared->lookups ? shared->lookups->object_type(scoring_upper(*name)) : std::nullopt;
        if (!found) return nothing();
        return one(lua::Value{lua::Handle{shared->type_kind, *found}});
    }); !bound) return bound;
    if (auto bound = bind_one("Find_Player", [shared](lua::BindingContext&, const lua::ValueList& args) {
        const auto* name = args.size() == 1 ? std::get_if<std::string>(&args[0].data) : nullptr;
        if (name == nullptr) return Values::failure(error("Find_Player expects a faction name"));
        const auto key = scoring_upper(*name);
        const auto found = key == "LOCAL" ? shared->local_player
            : shared->lookups ? shared->lookups->player_by_faction(key) : std::nullopt;
        if (!found) return nothing();
        return one(lua::Value{lua::Handle{shared->player_kind, *found}});
    }); !bound) return bound;
    if (auto bound = bind_one("Get_Game_Mode", [shared](lua::BindingContext&, const lua::ValueList&) {
        return one(lua::Value::text(shared->mode));
    }); !bound) return bound;
    // L-54, L-59: the scoring script runs in the game's Lua environment, so it draws random numbers like any other script (a
    // mod's results functions answer with them). The draws come from the scoring instance's own stream, keyed by the game
    // seed (scoring_stream_seed): a results query never moves a battle or campaign draw. Free_Random takes the same stream, as
    // in the tactical AI host (RGC-199).
    namespace game_random = script::foc::game_random;
    if (auto bound = bind_one("GameRandom", [](lua::BindingContext& context, const lua::ValueList& args) {
        return game_random::random_call(context, args, false, "GameRandom");
    }); !bound) return bound;
    if (auto bound = bind_one("GameRandom.Get_Float", game_random::random_float); !bound) return bound;
    if (auto bound = scheduler.register_free_random([](lua::BindingContext& context, const lua::ValueList& args) {
        return game_random::random_call(context, args, false, "GameRandom.Free_Random");
    }); !bound) return bound;
    // Presentation only: the scoring phase has no GUI, and a mod's Game_Mode_Ending_Event drives its result buttons
    // unconditionally, so these answer nothing (nil) and never fail.
    for (const auto name : {"GUI_Component_Enable", "GUI_Component_Visibility"}) {
        if (auto bound = bind_one(name, [](lua::BindingContext&, const lua::ValueList&) { return nothing(); }); !bound) return bound;
    }
    // Names that return data the scoring phase has no host for: each fails with its own message instead of an
    // anonymous nil call. Registered through refuse_one, which the Lua API scan does not read as a binding: they
    // are still gaps in plan/lua-gap-plan.json.
    // The battle's scoring host binds the two live-object names through this helper, which the Lua API scan does not read
    // as a binding: the same file also serves the campaign's scoring host, which still lacks both.
    const auto bind_live = [&](const std::string_view name, lua::Binding binding) {
        return scheduler.register_binding(name, std::move(binding));
    };
    const bool live = shared->lookups != nullptr && shared->lookups->hosts_live_objects() && shared->object_kind != 0;
    if (auto bound = refuse_one(scheduler, "Find_First_Object"); !bound) return bound;
    if (!live) {
        if (auto bound = refuse_one(scheduler, "Find_All_Objects_Of_Type"); !bound) return bound;
        return Void::success();
    }
    // The scoring script runs in the game's own Lua environment, so a battle's scoring script lists the battle's
    // objects like any other script of it (WSU-21, RGC-112). The filters are the tactical AI host's: a player, a type
    // handle or name, property names, category names, in any order.
    if (auto bound = bind_live("Find_All_Objects_Of_Type", [shared](lua::BindingContext& context, const lua::ValueList& args) {
        ScoringLookups::ObjectFilter filter;
        const auto unrestricted = [](const std::uint64_t bits) { return bits == ~std::uint64_t{}; };
        const auto mask = [&](const std::string& text, const bool categories) -> std::optional<std::uint64_t> {
            std::uint64_t bits = 0;
            std::string name;
            bool valid = true;
            const auto flush = [&] {
                const auto found = name.empty() ? std::nullopt
                    : categories ? shared->lookups->category_bit(scoring_upper(name)) : shared->lookups->property_bit(scoring_upper(name));
                if (!found) valid = false;
                else bits |= *found;
                name.clear();
            };
            for (const char ch : text) {
                if (ch == '|') flush();
                else if (ch != ' ' && ch != '\t') name.push_back(ch);
            }
            flush();
            return valid ? std::optional<std::uint64_t>{bits} : std::nullopt;
        };
        // Debug build (rig run, GameScoring state): an unresolved filter, or none, is logged as an error of the call and
        // ends the scoring script; the battle goes on. The failure stops the calling thread (the scheduler's rule for a
        // script error); the host reports it and keeps the session.
        const auto soft = [&](std::string message) { return Values::failure(error(std::move(message))); };
        // The two texts the original logs for a filter it cannot use: its own engine function error, after which the debug
        // build drops the script (L-60). The host is told so it ends the scoring instance.
        const auto engine_error = [&](std::string message) {
            shared->lookups->engine_function_failed();
            return soft(std::move(message));
        };
        bool any = false;
        std::size_t position = 0;
        for (const auto& argument : args) {
            ++position;
            if (const auto* handle = std::get_if<lua::Handle>(&argument.data)) {
                if (handle->kind == shared->player_kind) { filter.player = handle->id; any = true; continue; }
                if (handle->kind == shared->type_kind && !filter.type) { filter.type = handle->id; any = true; continue; }
            } else if (const auto* name = std::get_if<std::string>(&argument.data)) {
                if (unrestricted(filter.properties)) {
                    if (const auto bits = mask(*name, false)) { filter.properties = *bits; any = true; continue; }
                }
                if (unrestricted(filter.categories)) {
                    if (const auto bits = mask(*name, true)) { filter.categories = *bits; any = true; continue; }
                }
                if (!filter.type) {
                    if (const auto found = shared->lookups->object_type(scoring_upper(*name))) { filter.type = *found; any = true; continue; }
                }
            }
            return engine_error("FindAllObjectsOfType -- unknown filter parameter " + std::to_string(position) + ".");
        }
        if (!any) return engine_error("FindAllObjectsOfType -- Expected a filter parameter.");
        std::uint64_t visited = 0;
        const auto found = shared->lookups->live_objects(filter, visited);
        context.charge_host_work(visited);
        if (!found) return soft("Find_All_Objects_Of_Type: the battle's objects are not available in this phase of the scoring script");
        std::vector<lua::Value> out;
        out.reserve(found->size());
        for (const auto id : *found) out.push_back(lua::Value{lua::Handle{shared->object_kind, id}});
        return one(lua::Value{std::move(out)});
    }); !bound) return bound;
    // V-20: FogOfWar.Reveal_All(player) holds every cell of that player's fog grid revealed for the rest of the battle.
    // The reveal is a battle command, so the scorer only names the player; its owner issues the command.
    if (auto bound = bind_live("FogOfWar.Reveal_All", [shared](lua::BindingContext& context, const lua::ValueList& args) {
        if (args.empty()) return Values::failure(error("FogOfWar.Reveal_All: requires a player argument"));
        const auto* player = std::get_if<lua::Handle>(&args[0].data);
        if (player == nullptr || player->kind != shared->player_kind)
            return Values::failure(error("FogOfWar.Reveal_All: expected a player object as first argument"));
        context.issue_command(std::string(scoring_reveal_all_command), {args[0]});
        return nothing();
    }); !bound) return bound;
    return Void::success();
}

bool ScoringEnvironment::owns(const lua::ScriptCommand& command) const noexcept {
    return command.verb == lua::global_value_command;
}

Void ScoringEnvironment::apply(const lua::ScriptCommand& command) {
    const auto& args = command.arguments;
    if (args.size() != 2) return Void::success(); // a refused table write stages the name alone; already reported
    const auto* key = std::get_if<std::string>(&args[0].data);
    if (key == nullptr) return Void::failure(error("GlobalValue.Set expects a name"));
    if (*key == "Allow_AI_Controlled_Fog_Reveal") {
        const auto* number = std::get_if<Number>(&args[1].data);
        if (number == nullptr) return Void::failure(error("scoring fog policy is not numeric"));
        allow_ai_fog_reveal_ = *number;
    }
    const bool erase = std::holds_alternative<std::monostate>(args[1].data);
    if (shared_) {
        staged_.push_back(command);
        staged_values_.insert_or_assign(*key, erase ? std::nullopt : std::optional<lua::Value>(args[1]));
        return Void::success();
    }
    if (erase) globals_.erase(*key);
    else globals_.insert_or_assign(*key, args[1]);
    return Void::success();
}

core::Result<std::vector<lua::ScriptCommand>> ScoringEnvironment::share(lua::GlobalValueReader reader) {
    using Out = core::Result<std::vector<lua::ScriptCommand>>;
    // A second battle would get an empty seed and take the reader away from the first one.
    if (shared_) return Out::failure(error("this scoring host already shares another battle's GlobalValue registry"));
    std::vector<lua::ScriptCommand> seeded;
    seeded.reserve(globals_.size());
    for (auto& [key, value] : globals_) {
        lua::ScriptCommand write;
        write.sequence = seeded.size();
        write.verb = std::string(lua::global_value_command);
        write.arguments = {lua::Value::text(key), std::move(value)};
        seeded.push_back(std::move(write));
    }
    globals_.clear();
    shared_ = std::move(reader);
    return Out::success(std::move(seeded));
}

std::vector<lua::ScriptCommand> ScoringEnvironment::take_writes() {
    staged_values_.clear();
    return std::exchange(staged_, {});
}

void ScoringEnvironment::write(std::ostream& out) const {
    out << ' ' << globals_.size();
    for (const auto& [key, value] : globals_) {
        out << ' ' << std::quoted(key);
        if (const auto* flag = std::get_if<bool>(&value.data)) out << " b " << int(*flag);
        else if (const auto* number = std::get_if<Number>(&value.data)) out << " n " << number->repr;
        else if (const auto* text = std::get_if<std::string>(&value.data)) out << " s " << std::quoted(*text);
        else if (const auto* list = std::get_if<lua::ValueList>(&value.data)) {
            const auto table = lua::encode_global_table(*list);
            if (table) out << " t " << std::quoted(table->encoded);
            else out << " z";
        } else out << " z"; // an engine handle never enters the registry (L-55); kept total, read() refuses it
    }
}

core::Result<ScoringEnvironment::Globals> ScoringEnvironment::read(std::istream& in, const std::uint64_t byte_bound) {
    using Out = core::Result<Globals>;
    std::uint64_t count{};
    if (!(in >> count) || count > byte_bound) return Out::failure(error("invalid scoring global count"));
    Globals globals;
    for (std::uint64_t i = 0; i < count; ++i) {
        std::string key, tag;
        if (!(in >> std::quoted(key) >> tag)) return Out::failure(error("invalid scoring global entry"));
        lua::Value value;
        if (tag == "b") {
            int flag{};
            if (!(in >> flag) || flag < 0 || flag > 1) return Out::failure(error("invalid scoring global flag"));
            value = lua::Value{flag != 0};
        } else if (tag == "n") {
            std::uint64_t repr{};
            if (!(in >> repr)) return Out::failure(error("invalid scoring global number"));
            Number restored{0};
            restored.repr = repr;
            value = lua::Value::number(restored);
        } else if (tag == "s") {
            std::string text;
            if (!(in >> std::quoted(text))) return Out::failure(error("invalid scoring global text"));
            value = lua::Value::text(std::move(text));
        } else if (tag == "t") {
            lua::GlobalTable table;
            if (!(in >> std::quoted(table.encoded))) return Out::failure(error("invalid scoring global table"));
            auto list = lua::decode_global_table(table);
            if (!list) return Out::failure(error("invalid scoring global table"));
            value = std::move(*list);
        } else return Out::failure(error("invalid scoring global tag"));
        if (!globals.emplace(std::move(key), std::move(value)).second) return Out::failure(error("duplicate scoring global"));
    }
    return Out::success(std::move(globals));
}

bool is_scoring_creation_fault(const std::string_view code) noexcept { return lua::codes::is_script_content_fault(code); }

// Every report of the scoring script's own run (a warning, a script error, an API the host lacks, a quota) ends at most
// that script's thread or handler call: the debug build stops the thread on an error of its own and the battle goes on.
// Allow-list (FH-17, as the tactical AI host): any other code is the host's failure and fails the visit.
bool is_scoring_script_report(const std::string_view code) noexcept {
    namespace codes = lua::codes;
    return lua::codes::is_script_content_fault(code) || code == codes::invalid_request || code == codes::missing_api
        || code == codes::unsupported_api || code == codes::script_warning;
}

} // namespace eawr::platform
