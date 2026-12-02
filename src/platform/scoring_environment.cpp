#include "eawr/platform/scoring_environment.hpp"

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
    // Presentation only: the scoring phase has no GUI, and a mod's Game_Mode_Ending_Event drives its result buttons
    // unconditionally, so these answer nothing (nil) and never fail.
    for (const auto name : {"GUI_Component_Enable", "GUI_Component_Visibility"}) {
        if (auto bound = bind_one(name, [](lua::BindingContext&, const lua::ValueList&) { return nothing(); }); !bound) return bound;
    }
    // Names that return data the scoring phase has no host for: each fails with its own message instead of an
    // anonymous nil call. Registered through refuse_one, which the Lua API scan does not read as a binding: they
    // are still gaps in plan/lua-gap-plan.json.
    for (const auto name : {"Find_First_Object", "Find_All_Objects_Of_Type"}) {
        if (auto bound = refuse_one(scheduler, name); !bound) return bound;
    }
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

std::vector<lua::ScriptCommand> ScoringEnvironment::share(lua::GlobalValueReader reader) {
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
    return seeded;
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
        else out << " z"; // an engine handle or a table never enters the registry (L-55); kept total, read() refuses it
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
        } else return Out::failure(error("invalid scoring global tag"));
        if (!globals.emplace(std::move(key), std::move(value)).second) return Out::failure(error("duplicate scoring global"));
    }
    return Out::success(std::move(globals));
}

} // namespace eawr::platform
