#include "eawr/script/program_identity.hpp"
#include "eawr/campaign/fleets.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/campaign/story_gui_request.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/core/ascii.hpp"
#include "galactic_object_perception.hpp"
#include "galactic_story_target.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include "galactic_story_random.hpp"
#include "story_tray.hpp"
#include "eawr/script/authoritative/tray_api.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"
#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/script/authoritative/letter_box.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/script/script_text.hpp"
#include "eawr/sim/world.hpp"
#include "../script/foc/fleet_assembly.hpp"
#include "../script/foc/story_plot_bindings.hpp"
#include "../script/foc/mode_time.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <system_error>
#include <iterator>
#include <limits>
#include <map>
#include <span>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::campaign {
namespace {

namespace auth = script::authoritative;
namespace story = sim::galactic::story;

constexpr std::string_view library_prefix = "data/scripts/library/";
constexpr std::string_view miscellaneous_prefix = "data/scripts/miscellaneous/";
constexpr std::string_view miscellaneous_directory = "Data/Scripts/Miscellaneous/";
constexpr std::string_view story_prefix = "data/scripts/story/";
constexpr std::string_view library_prefix_directory = "Data/Scripts/Library/";
constexpr std::string_view story_directory = "Data/Scripts/Story/";
// ML-31: the folders the original registers at startup, in its search order. An object script's `require` takes the first
// folder that holds the module (L-03a).
constexpr std::array<std::string_view, 5> object_script_directories{library_prefix_directory, "Data/Scripts/GameObject/",
    "Data/Scripts/FreeStore/", miscellaneous_directory, story_directory};

// L-57: the native host names why Prevent_AI_Usage had no effect. An object the AI free store does not track and an owner
// without an AI pool (a human seat) are different warnings, and the script goes on.
std::string prevent_ai_usage_warning(const auth::ValueList& answer) {
    const auto* reason = answer.size() == 2 ? std::get_if<std::string>(&answer[1].data) : nullptr;
    return reason && *reason == "actor" ? "Prevent_AI_Usage: the object is not known to the AI free store"
                                        : "Prevent_AI_Usage: the owner has no initialized AI pool";
}

// Staged by the bindings below, committed in command order by GalacticStoryLink::commit.
constexpr std::string_view verb_story_event = "galactic.story_event";            // name, has object ("1"/"0"), planet name
constexpr std::string_view verb_story_flag_clear = "galactic.story_flag_clear";  // player, planet, name (decimal text)

// WST-126: Set_Tech_Level, Lock_Tech and Unlock_Tech reserve the journal entry their ordered commit writes, as Invade does, so a call
// without room is an error of the script. A scheduler without an ordered world host has no batch to reserve in: its commit asks.
core::Result<auth::ValueList> keep_technology_entry(auth::BindingContext& context, const std::string_view call, const std::uint64_t player,
    const std::string& name, const std::string& level) {
    auto kept = context.apply_immediate(verb_keep_journal_entry, {auth::Value::text(std::string(call)),
        auth::Value{auth::Handle{script::foc::handle_player, player}}, auth::Value::text(name), auth::Value::text(level)});
    if (!kept && kept.error().code == auth::codes::missing_api) return core::Result<auth::ValueList>::success({});
    return kept;
}

constexpr std::string_view player_module = "EAWR/Story/Players.lua";
// Marks an unusable filter: the original logs it and answers nil (RGC-112), unlike a failure while scanning the world.
constexpr std::string_view object_filter_error = "galactic-object-filter";
// WST-90: validate in Lua before crossing the host value boundary. Non-string graphs and functions never need conversion.
constexpr std::string_view player_source = R"LUA(
local lookup = EAWR_Story_Player.Lookup
local kind = type
function Find_Player(...)
    if arg.n ~= 1 or kind(arg[1]) ~= "string" then return lookup() end
    return lookup(arg[1])
end
)LUA";

// The object host's weighted type list. The list is an object of the script's own state, so its weights are retained with the
// instance (saved, hashed and rolled back with the Lua graph). Parse is called without a receiver: `list.Parse(names, weights)`.
// Names are kept upper-case, like every type and category name the hosts compare; a name and its weight stay index-aligned.
// Lengths follow the debug build (GOL-18): extra weights are ignored; a name without a weight logs one warning (the native
// EAWR_Weighted_List.Mismatch), keeps the pairs before it and the script goes on.
constexpr std::string_view weighted_list_module = "EAWR/Object/WeightedTypeList.lua";
constexpr std::string_view weighted_list_source = R"LUA(
local mismatch = EAWR_Weighted_List.Mismatch
WeightedTypeList = {}

function WeightedTypeList.Create()
    local list = {}
    list.Names = {}
    list.Weights = {}
    list.Parse = function(...)
        if arg.n ~= 2 or type(arg[1]) ~= "table" or type(arg[2]) ~= "table" then
            error("WeightedTypeList.Parse expects a table of names and a table of weights")
        end
        local names = arg[1]
        local weights = arg[2]
        local name_count = table.getn(names)
        local weight_count = table.getn(weights)
        -- The names drive the pass: weights beyond the last name are ignored, and a name with no weight after it logs one
        -- warning and ends the pass with the pairs before it kept (the list is rebuilt from empty on every call). An entry
        -- that is not a text name with a numeric weight is reported and skipped, the pass goes on.
        local parsed_names = {}
        local parsed_weights = {}
        list.Names = parsed_names
        list.Weights = parsed_weights
        for index = 1, name_count do
            if index > weight_count then
                mismatch("types and weights are mismatched")
                return
            end
            if type(names[index]) ~= "string" or type(weights[index]) ~= "number" then
                mismatch("invalid entry " .. index)
            else
                local kept = table.getn(parsed_names) + 1
                parsed_names[kept] = string.upper(names[index])
                parsed_weights[kept] = weights[index]
            end
        end
    end
    return list
end
)LUA";

core::Diagnostic problem(std::string message) {
    core::Diagnostic out;
    out.code = std::string(auth::codes::invalid_request);
    out.message = std::move(message);
    return out;
}

// L-61: a script error the original raises: reported, the script's exit flag set, no value; the thread runs on to its yield.
core::Result<auth::ValueList> script_error_exit(auth::BindingContext& context, std::string message) {
    context.report(auth::codes::invalid_request, std::move(message));
    context.request_exit();
    return core::Result<auth::ValueList>::success({});
}

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& character : out) if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return out;
}

// Calls `visit` with every literal module name `text` requires.
template <typename Visit> void each_required_name(const std::string_view text, const Visit& visit) {
    for (auto at = text.find("require"); at != std::string_view::npos; at = text.find("require", at + 7)) {
        auto i = at + 7;
        const auto skip_blank = [&] { while (i < text.size() && (text[i] == ' ' || text[i] == '\t')) ++i; };
        skip_blank();
        if (i < text.size() && text[i] == '(') { ++i; skip_blank(); }
        if (i >= text.size() || (text[i] != '"' && text[i] != '\'')) continue;
        const char quote = text[i++];
        const auto end = text.find(quote, i);
        if (end == std::string_view::npos) continue;
        visit(text.substr(i, end - i));
    }
}

// UB1: the original builds each candidate file name from a LUA_PATH directory and the require name verbatim and opens it through its
// file layer, so a literal require that climbs with ".." (a Library script requiring "../../CustomFactionName") reaches the loose file
// it names. The session manifest is a fixed set of files; this adds exactly the files that a literal require of a pinned module names
// after the parent steps are folded and that the mounted layers hold, never a directory and never a name built at run time.
void admit_parent_requires(const vfs::Vfs& files, script::ScriptModules& modules, std::span<const std::string_view> directories) {
    for (bool added = true; added;) {
        added = false;
        std::set<std::string> wanted;
        for (const auto& [path, script] : modules) {
            const script::SearchableScript searchable(script);
            each_required_name(searchable.text(), [&](const std::string_view name) {
                if (name.find("..") == std::string::npos || name.find('\n') != std::string::npos) return;
                for (const auto directory : directories)
                    if (auto folded = auth::ModuleManifest::fold_parent_steps(std::string(directory) + std::string(name) + ".lua"))
                        wanted.insert(lower(*folded));
            });
        }
        for (const auto& path : wanted) {
            if (modules.contains(path)) continue;
            auto script = script::read_script(files, path);
            if (!script) continue; // not mounted: the original finds no file either
            modules.emplace(path, std::move(script).value());
            added = true;
        }
    }
}

std::string trimmed(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    return std::string(text);
}

std::string upper_text(std::string_view text) {
    std::string out(text);
    for (char& character : out) if (character >= 'a' && character <= 'z') character = static_cast<char>(character - ('a' - 'A'));
    return out;
}

// WST-56: what a type or planet handle reads as when a script hands it to Set_Event_Parameter / Set_Reward_Parameter: the
// upper-case name, as the event's XML token would be written. A planet the campaign does not place has no name here.
// Every other handle kind that reaches this is a game object, whose ID is looked up among the planets without asking what it is:
// planets, fleets and their units share one ID space that never reuses an ID (sim/galactic/types.hpp), so another object's ID
// never reads as a planet: it has no name here.
script::foc::StoryTokenNames story_token_names(const GalacticStoryPlayers& players) {
    std::map<std::uint64_t, std::string> types, planets;
    for (const auto& [name, id] : players.types) types.try_emplace(id, upper_text(name));
    for (const auto& [name, id] : players.unplaced_types) types.try_emplace(id, upper_text(name));
    for (const auto& [name, id] : players.planets) planets.try_emplace(id, upper_text(name));
    return [types = std::move(types), planets = std::move(planets)](const auth::Handle& handle) -> std::optional<std::string> {
        const auto& names = handle.kind == script::foc::handle_type ? types : planets;
        const auto found = names.find(handle.id);
        if (found == names.end()) return std::nullopt;
        return found->second;
    };
}

std::optional<std::uint64_t> number_text(const auth::Value& value) {
    const auto* text = std::get_if<std::string>(&value.data);
    if (!text) return std::nullopt;
    std::uint64_t out{};
    const auto parsed = std::from_chars(text->data(), text->data() + text->size(), out);
    if (parsed.ec != std::errc{} || parsed.ptr != text->data() + text->size()) return std::nullopt;
    return out;
}

// WST-91/92: prepare the full faction database once; the first matching player is the lowest player-table ID.
// Project deviation from WST-91: a per-peer local player cannot enter the multiplayer lockstep simulation.
// The shared co-op faction is the one deterministic exception: every peer derives the same value.
auth::Binding make_player_lookup(const GalacticStoryPlayers& players, bool multiplayer) {
    std::map<std::string, std::optional<sim::galactic::PlayerId>> factions;
    for (const auto& name : players.factions) factions.try_emplace(lower(name), std::nullopt);
    bool local_registered = false, shared_registered = false;
    for (const auto& player : players.players) {
        local_registered |= players.local_player && player.id == *players.local_player;
        shared_registered |= players.shared_local_player && player.id == *players.shared_local_player;
        const auto found = factions.find(lower(player.faction));
        if (found != factions.end() && (!found->second || player.id < *found->second)) found->second = player.id;
    }
    const auto local = multiplayer ? (shared_registered ? players.shared_local_player : std::nullopt)
                                   : (local_registered ? players.local_player : std::nullopt);
    return [factions = std::move(factions), local](auth::BindingContext& context, const auth::ValueList& arguments) {
        using Lookup = core::Result<auth::ValueList>;
        const auto invalid = [&](std::string message) {
            context.report(auth::codes::invalid_request, std::move(message));
            context.request_exit();
            return Lookup::success({});
        };
        // WST-90: string-only, exact arity; diagnostics stop this script even without a log sink.
        if (arguments.size() != 1 || !std::holds_alternative<std::string>(arguments.front().data))
            return invalid("Find_Player requires exactly one string argument");
        const auto name = lower(std::get<std::string>(arguments.front().data));
        auto player = local;
        if (name != "local") {
            const auto found = factions.find(name);
            if (found == factions.end()) return invalid("Find_Player: unknown faction '" + std::get<std::string>(arguments.front().data) + "'");
            player = found->second;
        }
        // WST-93: the sandbox interns each player's handle independently in each script's wrapper registry.
        if (player) return Lookup::success({auth::Value{auth::Handle{script::foc::handle_player, *player}}});
        return Lookup::success({});
    };
}

// #7102/#7964: Player.Is_Human for a registered player; anything else is a named fault. One rule for the story host and the
// object-script host: whether a human controls the faction in the completed world (WGS-P10), so a faction a person takes over is
// human from that tick on, and not once its last person has left. A campaign without the seat-control policy answers its setup's
// seats. The story host reads the world through `reader`; the object host has none and asks its world host.
core::Result<void> register_player_is_human(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players,
    const auth::GalacticSnapshotReader& reader) {
    std::map<std::uint64_t, bool> humans;
    for (const auto& player : players.players) humans.emplace(player.id, player.human);
    return scheduler.register_method(script::foc::handle_player, "Is_Human",
        [humans = std::move(humans), reader](auth::BindingContext& context, const auth::ValueList& arguments) {
            using HumanResult = core::Result<auth::ValueList>;
            const auto* self = arguments.empty() ? nullptr : std::get_if<auth::Handle>(&arguments.front().data);
            if (!self || self->kind != script::foc::handle_player || arguments.size() != 1 || !humans.contains(self->id))
                return HumanResult::failure(problem("Is_Human requires a registered player"));
            if (reader) {
                const auto snapshot = reader();
                const auto human = snapshot ? sim::galactic::human_controls(*snapshot, static_cast<sim::galactic::PlayerId>(self->id)) : std::nullopt;
                if (human) return HumanResult::success({auth::Value{*human}});
            } else {
                auto answer = context.query_immediate("galactic.human_controls", {arguments.front()});
                if (answer && !answer.value().empty()) return answer;
                if (!answer && answer.error().code != auth::codes::missing_api) return answer;
            }
            return HumanResult::success({auth::Value{humans.at(self->id)}});
        });
}


// RGC-126: Get_Name reads the player record's stored display name, including an empty string.
core::Result<void> register_player_name(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players) {
    std::map<std::uint64_t, std::string> names;
    for (const auto& player : players.players) names.emplace(player.id, player.name);
    return scheduler.register_method(script::foc::handle_player, "Get_Name",
        [names = std::move(names)](auth::BindingContext& context, const auth::ValueList& arguments) {
            using Values = core::Result<auth::ValueList>;
            const auto* self = arguments.size() == 1 ? std::get_if<auth::Handle>(&arguments.front().data) : nullptr;
            if (!self || self->kind != script::foc::handle_player) {
                // Audit S4 class: the retail argument helpers log and answer nil, the thread runs on (RS-01, walked on Find_Player and others; not walked
                // on Get_Name). Never stricter than retail: a warning and no value, not a script error.
                context.report(auth::codes::script_warning, "Player.Get_Name: needs a player and no other argument; answered nothing");
                return Values::success({});
            }
            const auto found = names.find(self->id);
            return found == names.end() ? Values::success({}) : Values::success({auth::Value::text(found->second)});
        });
}

// GA-14: Type.Get_Max_Range() and Type.Get_Min_Range() answer the type's authored targeting reach (Targeting_Max_Attack_Distance and
// Targeting_Min_Attack_Distance, the values the galactic AI's type facts hold). They check no parameter and always answer a number, so a type
// the host holds no facts for answers 0 instead of ending the script. Each name is written out at its registration so the coverage scan reads it.
auth::Binding type_reach_binding(const GalacticStoryPlayers& players, const bool maximum) {
    return [reach = players.type_reach, maximum](auth::BindingContext&, const auth::ValueList& arguments) {
        using Values = core::Result<auth::ValueList>;
        const auto* self = !arguments.empty() ? std::get_if<auth::Handle>(&arguments.front().data) : nullptr;
        const auto found = self && self->kind == script::foc::handle_type ? reach.find(self->id) : reach.end();
        if (found == reach.end()) return Values::success({auth::Value::number(script::numeric::LuaNumber{})});
        return Values::success({auth::Value::number(maximum ? found->second.max : found->second.min)});
    };
}

// GA-20: Type.Get_Tech_Level() answers the type's Tech_Level and checks no parameter. A type without the tag, or without
// facts here, answers 0, the original's default.
core::Result<void> register_type_tech_level(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players) {
    return scheduler.register_method(script::foc::handle_type, "Get_Tech_Level",
        [levels = players.type_tech_levels](auth::BindingContext&, const auth::ValueList& arguments) {
            using Values = core::Result<auth::ValueList>;
            const auto* self = !arguments.empty() ? std::get_if<auth::Handle>(&arguments.front().data) : nullptr;
            const auto found = self && self->kind == script::foc::handle_type ? levels.find(self->id) : levels.end();
            const auto level = found == levels.end() ? 0 : static_cast<int>(found->second);
            return Values::success({auth::Value::number(script::numeric::LuaNumber(level))});
        });
}

core::Result<void> register_type_reach(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players) {
    if (auto added = scheduler.register_method(script::foc::handle_type, "Get_Max_Range", type_reach_binding(players, true)); !added) return added;
    return scheduler.register_method(script::foc::handle_type, "Get_Min_Range", type_reach_binding(players, false));
}

// GOL-15: a player wrapper is valid while it names a player of the campaign, on both galactic script hosts. The data's own
// TestValid reads it, so a host without it makes every owner look missing.
static core::Result<void> register_player_valid(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players) {
    using Values = core::Result<auth::ValueList>;
    return scheduler.register_method(script::foc::handle_player, "Is_Valid", [roster = players.players](
            auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* player = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const bool found = player && player->kind == script::foc::handle_player
            && std::any_of(roster.begin(), roster.end(), [&](const auto& row) { return row.id == player->id; });
        return Values::success({auth::Value{found}});
    });
}

// RGC-125: Type.Get_Build_Cost, the type's authored credit cost without a producer, on both galactic script hosts.
core::Result<void> register_type_build_cost(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players) {
    return scheduler.register_method(script::foc::handle_type, "Get_Build_Cost", [costs = players.type_build_costs](
            auth::BindingContext&, const auth::ValueList& args) -> core::Result<auth::ValueList> {
        using Values = core::Result<auth::ValueList>;
        const auto* type = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        if (!type || type->kind != script::foc::handle_type) return Values::failure(problem("Get_Build_Cost requires a type"));
        const auto found = costs.find(type->id);
        if (found == costs.end()) return Values::failure(problem("Get_Build_Cost: galactic cost metadata unavailable"));
        return Values::success({auth::Value::number(script::numeric::from_fixed(found->second))});
    });
}

} // namespace

StoryGuiRegistry::StoryGuiRegistry(std::vector<std::string> linked_names) {
    names_.reserve(linked_names.size());
    for (const auto& name : linked_names) if (!name.empty()) names_.push_back(core::to_upper(name));
    std::sort(names_.begin(), names_.end());
    names_.erase(std::unique(names_.begin(), names_.end()), names_.end());
    std::string bytes = "story-gui-registry-v1";
    for (const auto& name : names_) bytes += std::to_string(name.size()) + ":" + name;
    digest_ = core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
}

bool StoryGuiRegistry::component(const std::string_view name) const {
    return std::binary_search(names_.begin(), names_.end(), core::to_upper(name));
}

std::string story_gui_coalesce_key(const std::string_view call, const std::string_view component) {
    auto key = std::string(call);
    key += '\n';
    key += core::to_upper(component);
    return key;
}

core::Result<StoryGuiRequest> parse_story_gui_request(std::string_view name,
    const auth::ValueList& arguments, const StoryGuiLookup& lookup) {
    using Result = core::Result<StoryGuiRequest>;
    StoryGuiRequest request;
    if (name == "GUI_Component_Visibility") request.kind = StoryGuiRequest::Kind::visibility;
    else if (name == "GUI_Component_Enable") request.kind = StoryGuiRequest::Kind::enable;
    else if (name == "GUI_Component_Text") request.kind = StoryGuiRequest::Kind::text;
    else if (name == "GUI_Button_Icon") request.kind = StoryGuiRequest::Kind::icon;
    else if (name == "GUI_Component_Stop_Flash") request.kind = StoryGuiRequest::Kind::stop_flash;
    else return Result::failure(problem("Unknown story GUI call"));
    const auto fail = [&](std::string message) { return Result::failure(problem(std::string(name) + ": " + message)); };
    const std::size_t count = request.kind == StoryGuiRequest::Kind::stop_flash ? 1
        : request.kind == StoryGuiRequest::Kind::icon ? 6 : 2;
    if (arguments.size() != count) return fail("invalid argument count");
    const auto* component = std::get_if<std::string>(&arguments[0].data);
    if (!component) return fail("component name must be a string");
    if (!lookup.component(*component)) return fail("component was not found");
    request.component = *component;
    if (request.kind == StoryGuiRequest::Kind::stop_flash) return Result::success(std::move(request));
    if (request.kind == StoryGuiRequest::Kind::visibility || request.kind == StoryGuiRequest::Kind::enable) {
        const auto* flag = std::get_if<bool>(&arguments[1].data);
        if (!flag) return fail("second argument must be a Boolean");
        request.flag = *flag;
    } else {
        const auto* value = std::get_if<std::string>(&arguments[1].data);
        if (!value) return fail("second argument must be a string");
        request.value = *value;
        // The initialized text service falls back to the supplied string when
        // no entry matches, including for an empty or dynamically built value.
        if (request.kind != StoryGuiRequest::Kind::text) {
            for (std::size_t index = 0; index < request.color.size(); ++index) {
                const auto* number = std::get_if<script::numeric::LuaNumber>(&arguments[index + 2].data);
                if (!number) return fail("color channels must be numbers");
                const auto channel = script::numeric::round_to_single(*number);
                if (channel < script::numeric::LuaNumber{0} || channel > script::numeric::LuaNumber{1})
                    return fail("color channel is out of range");
                request.color[index] = channel;
            }
        }
    }
    return Result::success(std::move(request));
}

struct GalacticStoryLink::Impl {
    script::foc::StoryPlotLinkHolder plots; // Get_Story_Plot's names and the plot-edit sink
    std::unique_ptr<GalacticStorySink> sink;
    GalacticStoryInvasion invade, repeated_invade; // WST-57
};

GalacticStoryLink::GalacticStoryLink() : impl_(std::make_unique<Impl>()) {}
GalacticStoryLink::~GalacticStoryLink() = default;

void GalacticStoryLink::bind(std::span<const story::SubPlotDef> definitions, std::unique_ptr<GalacticStorySink> sink) {
    impl_->sink = std::move(sink);
    auto* target = impl_->sink.get();
    impl_->plots.link = script::foc::StoryPlotLink::from(definitions,
        [target](const story::PlotCommand& command) { return target->plot(command); });
}

void GalacticStoryLink::set_invasion(GalacticStoryInvasion invade) { impl_->invade = std::move(invade); }
void GalacticStoryLink::set_repeated_invasion(GalacticStoryInvasion invade) { impl_->repeated_invade = std::move(invade); }

core::Result<void> GalacticStoryLink::commit(auth::ServiceReport& report) const {
    namespace foc = script::foc;
    auto* sink = impl_->sink.get();
    core::Result<void> failure = core::Result<void>::success();
    const auto note = [&](std::string object, std::string message) {
        core::LoadNote row;
        row.code = "EAWR-LOAD-1400";
        row.object = std::move(object);
        row.action = core::LoadAction::runtime_degraded;
        row.phase = core::LoadPhase::runtime;
        row.diagnostic_code = std::string(auth::codes::unsupported_api);
        row.message = std::move(message);
        report.load_notes.push_back(std::move(row));
    };
    std::erase_if(report.commands, [&](const auth::ScriptCommand& command) {
        const auto& args = command.arguments;
        if (command.verb == foc::verb_story_plot) {
            if (auto why = foc::detail::commit_story_plot(impl_->plots.link.get(), command); !why.empty())
                note("Get_Story_Plot:" + (args.size() > 1 && std::holds_alternative<std::string>(args[1].data)
                    ? std::get<std::string>(args[1].data) : std::string{}), "story plot request not applied: " + why);
            return true;
        }
        if (command.verb == verb_story_event) {
            const auto* name = args.size() == 3 ? std::get_if<std::string>(&args[0].data) : nullptr;
            const auto* has_object = args.size() == 3 ? std::get_if<std::string>(&args[1].data) : nullptr;
            const auto* planet = args.size() == 3 ? std::get_if<std::string>(&args[2].data) : nullptr;
            if (!name || !has_object || !planet) { note("Story_Event", "malformed story event request"); return true; }
            if (!sink) { note("Story_Event:" + *name, "story event not delivered: no plot engine is hosted"); return true; }
            story::TextNotice notice;
            notice.kind = story::Text::ai_notification;
            notice.text = *name;
            if (*has_object == "1") notice.planet = *planet;
            if (auto done = sink->notify(notice); !done && failure) failure = core::Result<void>::failure(done.error());
            return true;
        }
        if (command.verb == verb_story_invade) {
            const auto* planet = args.size() == 2 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
            const auto* listed = args.size() == 2 ? std::get_if<std::vector<auth::Value>>(&args[1].data) : nullptr;
            if (!planet || !listed) { note("Invade", "malformed landing order"); return true; }
            std::vector<sim::EntityId> transports;
            for (const auto& value : *listed)
                if (const auto* transport = std::get_if<auth::Handle>(&value.data)) transports.push_back(transport->id);
            if (impl_->repeated_invade) {
                const auto repeated = impl_->repeated_invade(planet->id, transports);
                if (!repeated && failure) failure = core::Result<void>::failure(repeated.error());
                if (!repeated || repeated.value()) return true;
            }
            if (!impl_->invade) { note("Invade", "landing not ordered: the campaign's landing owner is not bound"); return true; }
            if (auto landed = impl_->invade(planet->id, transports); !landed && failure)
                failure = core::Result<void>::failure(landed.error());
            return true;
        }
        if (command.verb == verb_story_flag_clear) {
            const auto player = args.size() == 3 ? number_text(args[0]) : std::nullopt;
            const auto planet = args.size() == 3 ? number_text(args[1]) : std::nullopt;
            const auto* name = args.size() == 3 ? std::get_if<std::string>(&args[2].data) : nullptr;
            if (!player || !planet || !name) { note("Check_Story_Flag", "malformed flag request"); return true; }
            if (sink) sink->clear_flag(static_cast<story::Player>(*player), *planet, *name);
            return true;
        }
        return false;
    });
    return failure;
}

std::size_t assign_unplaced_object_types(const data::Catalog& catalog, const sim::galactic::TypeId id_floor, GalacticStoryPlayers& players,
    const std::span<const FleetTypeBinding> bindings) {
    std::vector<std::string> names;
    for (const auto& definition : catalog.definitions())
        if (definition.category == data::Category::game_object && definition.active && definition.namespace_winner && !definition.id.empty())
            names.push_back(definition.id);
    const auto left_out = assign_unplaced_object_types(names, id_floor, players, bindings);
    // GA-14: an unplaced type has no AI type facts, so its reach is read from its definition: the nearest real value along the variant
    // chain (a blank or unreadable one leaves the inherited value, ML-24). Read without resolving the object, so nothing is cached.
    for (const auto& [name, id] : players.unplaced_types) {
        std::optional<script::numeric::LuaNumber> maximum, minimum;
        std::set<const data::Definition*> visited;
        const auto* definition = catalog.find(name, data::Category::game_object);
        while (definition != nullptr && !(maximum && minimum) && visited.insert(definition).second) {
            std::optional<script::numeric::LuaNumber> own_maximum, own_minimum;
            std::string base;
            for (const auto& tag : definition->root.children) {
                const auto key = upper_text(tag.name);
                if (key == "VARIANT_OF_EXISTING_TYPE") {
                    if (base.empty()) base = trimmed(tag.raw_text);
                    continue;
                }
                auto* own = key == "TARGETING_MAX_ATTACK_DISTANCE" ? &own_maximum : key == "TARGETING_MIN_ATTACK_DISTANCE" ? &own_minimum : nullptr;
                if (own == nullptr) continue;
                if (const auto value = data::fixed_value(tag)) *own = script::numeric::from_fixed(value.value());
            }
            if (!maximum) maximum = own_maximum;
            if (!minimum) minimum = own_minimum;
            definition = base.empty() ? nullptr : catalog.find(base, data::Category::game_object);
        }
        if (maximum || minimum)
            players.type_reach.insert_or_assign(id, GalacticStoryPlayers::TypeReach{maximum.value_or(script::numeric::LuaNumber{}),
                minimum.value_or(script::numeric::LuaNumber{})});
    }
    return left_out;
}

std::size_t assign_unplaced_object_types(std::span<const std::string> names, const sim::galactic::TypeId id_floor,
    GalacticStoryPlayers& players, const std::span<const FleetTypeBinding> bindings) {
    std::set<std::string> placed;
    sim::galactic::TypeId highest = id_floor;
    for (const auto& [name, id] : players.types) { placed.insert(upper_text(name)); highest = std::max(highest, id); }
    std::set<std::string> extra;
    for (const auto& name : names)
        if (!name.empty() && !placed.contains(upper_text(name))) extra.insert(upper_text(name));
    std::map<std::string, sim::galactic::TypeId> bound;
    for (const auto& binding : bindings) {
        highest = std::max(highest, binding.id);
        const auto [at, inserted] = bound.try_emplace(upper_text(binding.original_type), binding.id);
        if (!inserted && binding.id < at->second) at->second = binding.id;
    }
    players.unplaced_types.clear();
    std::size_t left_out{};
    for (const auto& name : extra) {
        if (const auto found = bound.find(name); found != bound.end()) players.unplaced_types.emplace_back(name, found->second);
        else if (highest == std::numeric_limits<sim::galactic::TypeId>::max()) ++left_out;
        else players.unplaced_types.emplace_back(name, ++highest);
    }
    return left_out;
}

core::Result<sim::galactic::TypeId> object_type_identity_floor(const std::span<const FleetTypeBinding> bindings, const std::size_t planets) {
    sim::galactic::TypeId floor{};
    for (const auto& binding : bindings) floor = std::max(floor, binding.id);
    if (planets > std::numeric_limits<sim::galactic::TypeId>::max() - floor)
        return core::Result<sim::galactic::TypeId>::failure(problem("Planet type identity exhausted."));
    return core::Result<sim::galactic::TypeId>::success(static_cast<sim::galactic::TypeId>(floor + planets));
}

// The union of the named flags ("A|B"), or nothing when any name is unknown (EX-56).
template <typename Names>
static std::optional<std::uint64_t> parse_name_mask(const Names& names, std::string_view text) {
    std::uint64_t bits{}; std::string name; bool valid = true;
    const auto flush = [&] {
        const auto found = names.find(upper_text(name));
        if (name.empty() || found == names.end()) valid = false;
        else bits |= found->second;
        name.clear();
    };
    for (const char ch : text) {
        if (ch == '|') flush();
        else if (ch != ' ' && ch != '\t') name.push_back(ch);
    }
    flush();
    return valid ? std::optional<std::uint64_t>{bits} : std::nullopt;
}

std::size_t assign_planet_object_types(const sim::galactic::TypeId id_floor, GalacticStoryPlayers& players) {
    std::map<std::string, sim::galactic::TypeId> known;
    sim::galactic::TypeId highest = id_floor;
    for (const auto* rows : {&players.types, &players.unplaced_types})
        for (const auto& [name, id] : *rows) {
            const auto [at, inserted] = known.try_emplace(upper_text(name), id);
            if (!inserted && id < at->second) at->second = id;
            highest = std::max(highest, id);
        }
    std::set<std::string> fresh;
    for (const auto& [name, planet] : players.planets) {
        static_cast<void>(planet);
        if (!name.empty() && !known.contains(upper_text(name))) fresh.insert(upper_text(name));
    }
    std::size_t left_out{};
    for (const auto& name : fresh) {
        if (highest == std::numeric_limits<sim::galactic::TypeId>::max()) ++left_out;
        else known.emplace(name, ++highest);
    }
    players.planet_types.clear();
    for (const auto& [name, planet] : players.planets) {
        const auto found = known.find(upper_text(name));
        if (found != known.end()) players.planet_types.emplace(planet, std::pair{name, found->second});
    }
    return left_out;
}

core::Result<GalacticObjectQueryCatalog> make_galactic_object_query_catalog(
    const units::UnitTables& tables, std::span<const std::pair<std::string, sim::galactic::TypeId>> bindings,
    std::span<const std::pair<std::string, sim::galactic::TypeId>> unplaced, const units::GalacticTypeTable* const types) {
    using Result = core::Result<GalacticObjectQueryCatalog>;
    GalacticObjectQueryCatalog result;
    for (const auto& entry : tables.categories)
        if (!result.categories.emplace(upper_text(entry.name), static_cast<std::uint64_t>(entry.value)).second)
            return Result::failure(problem("object query category vocabulary has duplicate names"));
    for (const auto& entry : tables.properties)
        if (!result.properties.emplace(upper_text(entry.name), static_cast<std::uint64_t>(entry.value)).second)
            return Result::failure(problem("object query property vocabulary has duplicate names"));
    for (const auto& [name, id] : bindings) {
        if (!id || name.empty()) return Result::failure(problem("object query requires names and nonzero type identities"));
        const auto [entry, inserted] = result.names.emplace(upper_text(name), id);
        if (!inserted && id < entry->second) entry->second = id;
        const auto* loaded = tables.find(name);
        GalacticObjectQueryType type{id, name, 0, 0, true};
        if (loaded) {
            type.categories = loaded->category_bits; type.properties = loaded->property_bits;
            type.hero = types && units::builds_hero(*types, name); // WTA-36
        } else type.qualified = false;
        if (!result.types.emplace(id, std::move(type)).second)
            return Result::failure(problem("object query requires distinct type identities"));
    }
    // A catalog type no object has: it names no category or property flags here and no actor carries its identity.
    for (const auto& [name, id] : unplaced) {
        if (!id || name.empty()) return Result::failure(problem("object query requires names and nonzero type identities"));
        result.names.emplace(upper_text(name), id);
        if (!result.types.emplace(id, GalacticObjectQueryType{id, name, 0, 0, false}).second)
            return Result::failure(problem("object query requires distinct type identities"));
    }
    return Result::success(std::move(result));
}

core::Result<GalacticObjectFilter> parse_galactic_object_filter(
    const auth::ValueList& arguments, const GalacticObjectQueryCatalog& catalog) {
    using Result = core::Result<GalacticObjectFilter>;
    GalacticObjectFilter filter;
    const auto unrestricted = [](const std::optional<std::uint64_t> bits) {
        return !bits || *bits == std::numeric_limits<std::uint64_t>::max();
    };
    const auto mask = [](const auto& names, std::string_view text) { return parse_name_mask(names, text); };
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const auto& argument = arguments[index];
        if (const auto* handle = std::get_if<auth::Handle>(&argument.data)) {
            if (handle->kind == script::foc::handle_player && handle->id <= std::numeric_limits<sim::galactic::PlayerId>::max()) {
                filter.player = static_cast<sim::galactic::PlayerId>(handle->id); continue;
            }
            if (handle->kind == script::foc::handle_type && !filter.type && catalog.types.contains(handle->id)) {
                filter.type = handle->id; continue;
            }
        }
        if (const auto* name = std::get_if<std::string>(&argument.data)) {
            if (unrestricted(filter.properties)) {
                if (const auto bits = mask(catalog.properties, *name)) { filter.properties = *bits; continue; }
            }
            if (unrestricted(filter.categories)) {
                if (const auto bits = mask(catalog.categories, *name)) { filter.categories = *bits; continue; }
            }
            if (!filter.type) {
                const auto found = catalog.names.find(upper_text(*name));
                if (found != catalog.names.end()) { filter.type = found->second; continue; }
            }
        }
        auto error = problem("FindAllObjectsOfType -- unknown filter parameter " + std::to_string(index + 1) + ".");
        error.code = object_filter_error;
        return Result::failure(std::move(error));
    }
    if (!filter.player && !filter.type && unrestricted(filter.categories) && unrestricted(filter.properties)) {
        auto error = problem("FindAllObjectsOfType -- Expected a filter parameter.");
        error.code = object_filter_error;
        return Result::failure(std::move(error));
    }
    return Result::success(std::move(filter));
}

core::Result<bool> matches_galactic_object_filter(const GalacticObjectFilter& filter, const sim::galactic::CensusObject& actor,
    const GalacticObjectQueryType* qualified_flags) {
    using Result = core::Result<bool>;
    if (actor.dead || actor.delete_pending || (filter.player && actor.owner != *filter.player)
        || (filter.type && actor.original_type != *filter.type)) return Result::success(false);
    const auto unrestricted = [](const std::optional<std::uint64_t> bits) {
        return !bits || *bits == std::numeric_limits<std::uint64_t>::max();
    };
    if (unrestricted(filter.categories) && unrestricted(filter.properties)) return Result::success(true);
    if (!qualified_flags || !qualified_flags->qualified)
        return Result::failure(problem("object query requires qualified category and property flags"));
    return Result::success((unrestricted(filter.categories) || (qualified_flags->categories & *filter.categories) != 0)
        && (unrestricted(filter.properties) || (qualified_flags->properties & *filter.properties) != 0));
}

core::Result<auth::ValueList> query_galactic_object_view(std::string_view name, const auth::ValueList& arguments,
    std::span<const sim::galactic::CensusObject> actors, const GalacticObjectQueryCatalog& catalog,
    const sim::PartitionExecutor& executor) {
    using Result = core::Result<auth::ValueList>;
    if (name == "galactic.object_find_all") {
        auto filter = parse_galactic_object_filter(arguments, catalog);
        if (!filter) return Result::failure(filter.error());
        std::vector<auth::ValueList> partitions(sim::tick_partition_count);
        std::vector<std::optional<core::Diagnostic>> errors(sim::tick_partition_count);
        auto scanned = executor.execute_phase("galactic-object-query", sim::tick_partition_count, [&](std::size_t partition) {
            const auto range = sim::partition_range(partition, actors.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& actor = actors[index];
                const auto type = catalog.types.find(actor.current_type);
                auto match = matches_galactic_object_filter(filter.value(), actor,
                    type == catalog.types.end() ? nullptr : &type->second);
                if (!match) { errors[partition] = match.error(); break; }
                if (match.value()) partitions[partition].push_back(auth::Value{auth::Handle{script::foc::handle_game_object, actor.id}});
            }
        });
        if (!scanned) return Result::failure(scanned.error());
        auth::ValueList found;
        for (std::size_t partition = 0; partition < partitions.size(); ++partition) {
            if (errors[partition]) return Result::failure(*errors[partition]);
            auto& rows = partitions[partition];
            found.insert(found.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        }
        // RGC-113: newest first, as the original walks its object list from the head. The actors come in ascending identity,
        // which is creation order.
        std::reverse(found.begin(), found.end());
        return Result::success({auth::Value{std::move(found)}});
    }
    if (name != "galactic.object_valid" && name != "galactic.object_type"
        && name != "galactic.object_owner" && name != "galactic.object_planet")
        return Result::failure(problem("unknown object query"));
    const auto* handle = arguments.size() == 1 ? std::get_if<auth::Handle>(&arguments.front().data) : nullptr;
    if (!handle || handle->kind != script::foc::handle_game_object)
        return Result::failure(problem("object query requires a game object"));
    const auto at = std::lower_bound(actors.begin(), actors.end(), handle->id,
        [](const auto& actor, auto id) { return actor.id < id; });
    const auto* actor = at != actors.end() && at->id == handle->id && !at->dead && !at->delete_pending ? &*at : nullptr;
    if (name == "galactic.object_valid") return Result::success({auth::Value{actor != nullptr}});
    if (!actor) return Result::success({});
    if (name == "galactic.object_type")
        return actor->original_type ? Result::success({auth::Value{auth::Handle{script::foc::handle_type, actor->original_type}}}) : Result::success({});
    if (name == "galactic.object_owner")
        return actor->owner ? Result::success({auth::Value{auth::Handle{script::foc::handle_player, actor->owner}}}) : Result::success({});
    if (name == "galactic.object_planet")
        return actor->planet ? Result::success({auth::Value{auth::Handle{script::foc::handle_game_object, actor->planet}}}) : Result::success({});
    return Result::failure(problem("unknown object query"));
}

// The live rows of one published world by original type and by owner, as positions in actor_records (ascending identity).
struct GalacticActorIndex {
    std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot;
    std::map<sim::galactic::TypeId, std::vector<std::uint32_t>> by_type;
    std::map<sim::galactic::PlayerId, std::vector<std::uint32_t>> by_owner;
    // What the batch itself created, as its find-all sees it (without what it removed), for the batch's current write
    // generation: a script that asks again between writes does not gather it again (IB5). Rebuilt at the next write.
    struct Created {
        std::uint64_t generation{};
        bool built{};
        std::map<sim::EntityId, const sim::galactic::CensusObject*> all;
        std::map<sim::galactic::TypeId, std::vector<const sim::galactic::CensusObject*>> by_type;
        std::map<sim::galactic::PlayerId, std::vector<const sim::galactic::CensusObject*>> by_owner;
        std::function<bool(sim::EntityId)> removed;
    };
    mutable Created created;
};

namespace {
const GalacticActorIndex& actor_index(const GalacticWorldBatch& batch) {
    auto& cached = batch.actor_index();
    auto snapshot = batch.found_world();
    if (cached && cached->snapshot == snapshot) return *cached;
    auto built = std::make_shared<GalacticActorIndex>();
    const auto records = snapshot->actor_records();
    for (std::size_t at = 0; at < records.size(); ++at) {
        const auto& actor = records[at];
        if (actor.dead || actor.delete_pending) continue; // no filter matches them
        built->by_type[actor.original_type].push_back(static_cast<std::uint32_t>(at));
        built->by_owner[actor.owner].push_back(static_cast<std::uint32_t>(at));
    }
    built->snapshot = std::move(snapshot);
    cached = std::move(built);
    return *cached;
}

// Find_All_Objects_Of_Type over the world as a script batch sees it: without what it removed, with what it created. Only the
// rows the filter's type or owner can name are copied and filtered (IB1); the script pays for those it visited.
core::Result<auth::ValueList> batch_find_all(const GalacticWorldBatch& batch, const auth::ValueList& args,
    const GalacticObjectQueryCatalog& catalog, const sim::PartitionExecutor& executor) {
    const auto filter = parse_galactic_object_filter(args, catalog);
    if (!filter) return core::Result<auth::ValueList>::failure(filter.error());
    const auto& index = actor_index(batch);
    const auto records = index.snapshot->actor_records();
    const auto& shadow = batch.shadow();
    static const std::vector<std::uint32_t> none;
    const std::vector<std::uint32_t>* bucket = nullptr; // null: a category or property filter alone reads every row
    const auto narrow = [&](const auto& buckets, const auto key) {
        const auto found = buckets.find(key);
        const auto* rows = found == buckets.end() ? &none : &found->second;
        if (!bucket || rows->size() < bucket->size()) bucket = rows;
    };
    if (filter.value().type) narrow(index.by_type, *filter.value().type);
    if (filter.value().player) narrow(index.by_owner, *filter.value().player);

    auto& created = index.created;
    // #13295: in a replay the world holds this batch's creations already; their rows are taken anew for each search, as a later call can
    // have changed them without a write.
    const auto own = batch.repeated_births();
    if (own || !created.built || created.generation != shadow.write_generation()) {
        created = {};
        created.removed = shadow.script_removed_reader();
        if (own) {
            for (const auto id : *own)
                if (const auto* row = batch.object(id); row && !created.removed(id)) created.all.emplace(id, row);
        } else if (!shadow.actor_changes().empty()) {
            const auto births = shadow.created_objects();
            for (const auto& change : shadow.actor_changes())
                if (const auto born = births.find(change.actor); born != births.end() && !created.removed(change.actor))
                    created.all.insert_or_assign(born->first, born->second);
        }
        for (const auto& [id, row] : created.all) {
            created.by_type[row->original_type].push_back(row);
            created.by_owner[row->owner].push_back(row);
        }
        created.generation = shadow.write_generation();
        created.built = true;
    }
    const auto& removed = created.removed;
    // The batch's own rows the filter can name, as the world's: the smaller of the type's and the owner's.
    static const std::vector<const sim::galactic::CensusObject*> no_births;
    std::vector<const sim::galactic::CensusObject*> every_birth;
    const std::vector<const sim::galactic::CensusObject*>* births = nullptr;
    const auto pick = [&](const auto& buckets, const auto key) {
        const auto found = buckets.find(key);
        const auto* rows = found == buckets.end() ? &no_births : &found->second;
        if (!births || rows->size() < births->size()) births = rows;
    };
    if (filter.value().type) pick(created.by_type, *filter.value().type);
    if (filter.value().player) pick(created.by_owner, *filter.value().player);
    if (!births) {
        for (const auto& [id, row] : created.all) every_birth.push_back(row);
        births = &every_birth;
    }
    const auto rows = bucket ? bucket->size() : records.size();
    std::vector<sim::galactic::CensusObject> actors; // ascending identity, as the view takes them
    actors.reserve(births->size() + (bucket ? 0 : rows));
    auto birth = births->begin();
    for (std::size_t at = 0; at < rows; ++at) {
        const auto& actor = records[bucket ? (*bucket)[at] : at];
        for (; birth != births->end() && (*birth)->id < actor.id; ++birth) actors.push_back(**birth);
        if (created.all.contains(actor.id)) continue; // the batch's own row answers
        if (!removed(actor.id)) actors.push_back(actor);
    }
    for (; birth != births->end(); ++birth) actors.push_back(**birth);
    batch.note_query_work((1 + rows + births->size()) * auth::host_record_visit_units);
    // A short list is not worth a phase of the pool; the answer is the same either way.
    const sim::InlineExecutor inline_executor;
    return query_galactic_object_view("galactic.object_find_all", args, actors, catalog,
        actors.size() < 1024 ? static_cast<const sim::PartitionExecutor&>(inline_executor) : executor);
}
}

void add_galactic_story_find_all_rule(GalacticWorldImmediateRules& rules, std::shared_ptr<const GalacticObjectQueryCatalog> catalog) {
    rules.queries.emplace("galactic.object_find_all", [catalog = std::move(catalog)](const GalacticWorldBatch& batch, const auth::ValueList& args) {
        const sim::InlineExecutor executor;
        return batch_find_all(batch, args, *catalog, executor);
    });
}

// GOL-23: Can_Move in the galactic mode, for an object that is no planet. `actor` is the object's census row, `fleet` its row
// among the world's fleets; an object may have either or both. Nothing for an object that is gone.
template <typename IsPlanet>
static std::optional<bool> galactic_can_move(const sim::galactic::CensusObject* actor, const sim::galactic::Fleet* fleet,
    const IsPlanet& is_planet) {
    if (actor ? actor->dead || actor->delete_pending : !fleet || fleet->members.empty()) return std::nullopt;
    // A world fleet's own planet link is `orbit`: 0 from its departure to its next arrival.
    if (fleet) return is_planet(fleet->orbit);
    if (actor->combat_role != sim::galactic::ActorCombatRole::fleet) return false;
    // The direct parent, as GA-16: the object holding it, else the planet it is at. Nothing climbs further up.
    return is_planet(actor->container && actor->container != actor->id ? actor->container : actor->planet);
}

void add_galactic_despawn_rule(GalacticWorldImmediateRules& rules) {
    using Values = core::Result<auth::ValueList>;
    rules.verbs.emplace("galactic.object_despawn", [](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* handle = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
        if (!handle || handle->kind != script::foc::handle_game_object)
            return Values::failure(problem("Despawn requires a game object"));
        const auto id = handle->id;
        if (auto staged = batch.shadow().stage_script_removal(id); !staged) return Values::failure(staged.error());
        return Values::success({});
    });
    // GA-15: whether an earlier call of this step removed the object, or the company that holds it.
    rules.queries.emplace("galactic.story_object_removed", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* handle = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
        if (!handle || handle->kind != script::foc::handle_game_object) return Values::failure(problem("Is_Valid requires an object"));
        return Values::success({auth::Value{batch.shadow().script_removed(handle->id)}});
    });
    // GOL-23: Can_Move over the batch, so an object this step created, moved or removed answers as it now is.
    rules.queries.emplace("galactic.object_can_move", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* handle = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
        if (!handle || handle->kind != script::foc::handle_game_object) return Values::failure(problem("Can_Move requires an object"));
        const auto& shadow = batch.shadow();
        if (shadow.planet(handle->id)) return Values::success({auth::Value{false}});
        if (shadow.script_removed(handle->id)) return Values::success({});
        // The actor rows hold this step's creations and removals. created_object would answer the first placement of a fleet
        // that a later merge of the step removed.
        const auto answer = galactic_can_move(batch.object(handle->id), batch.fleet(handle->id),
            [&shadow](sim::EntityId id) { return id && shadow.planet(id) != nullptr; });
        return answer ? Values::success({auth::Value{*answer}}) : Values::success({});
    });
    // GA-15: whether an object of this step lives, one created earlier in it included.
    rules.queries.emplace("galactic.story_object_valid", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* handle = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
        if (!handle || handle->kind != script::foc::handle_game_object) return Values::failure(problem("Is_Valid requires an object"));
        const auto& shadow = batch.shadow();
        if (shadow.planet(handle->id)) return Values::success({auth::Value{true}});
        if (shadow.script_removed(handle->id)) return Values::success({auth::Value{false}});
        if (const auto* actor = batch.object(handle->id)) return Values::success({auth::Value{!actor->dead && !actor->delete_pending}});
        if (batch.departing(handle->id)) return Values::success({auth::Value{true}}); // #12995: until the script's own call removes it
        const auto* fleet = batch.fleet(handle->id);
        return Values::success({auth::Value{fleet && !fleet->members.empty()}});
    });
    // GOL-09 (#10714): the facts of a live object as the batch holds it, one this step created included: owner, planet,
    // container, current type, original type (each 0 when it has none). Nothing for any other identity.
    rules.queries.emplace("galactic.story_object_facts", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* handle = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
        if (!handle || handle->kind != script::foc::handle_game_object) return Values::failure(problem("unknown object query"));
        const auto& shadow = batch.shadow();
        if (shadow.script_removed(handle->id)) return Values::success({});
        const auto* row = batch.object(handle->id);
        if (!row) row = shadow.created_object(handle->id);
        if (!row) if (const auto* leaving = batch.departing(handle->id); leaving && leaving->object) row = &*leaving->object;
        if (!row || row->dead || row->delete_pending) return Values::success({});
        const auto number = [](std::uint64_t value) { return auth::Value{auth::Handle{script::foc::handle_game_object, value}}; };
        return Values::success({number(row->owner), number(row->planet), number(row->container), number(row->current_type),
            number(row->original_type)});
    });
    // SSU-06, RGC-113: Find_First_Object over the same batch, so an object this step spawned is found and one it despawned is
    // not. Births are newer than every world actor, and the world's actors are in ascending identity.
    rules.queries.emplace("galactic.first_object_of_type", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* type = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
        if (!type || type->kind != script::foc::handle_type) return Values::failure(problem("Find_First_Object requires an object type"));
        const auto& shadow = batch.shadow();
        std::uint64_t visited = 0;
        // The batch's rows, gathered once: a step that spawned thousands must not be searched for every actor visited (IB4).
        const auto removed = shadow.script_removed_reader();
        const auto snapshot = batch.found_world();
        const auto records = snapshot->actor_records();
        // #13295: in a replay the shadow stands on the world after the whole step: its rows are the found world's, and this batch's births
        // are those of the creations it has repeated.
        const auto own = batch.repeated_births();
        const auto actor = own ? std::function<const sim::galactic::CensusObject*(sim::EntityId)>([records](sim::EntityId id) {
            const auto at = std::lower_bound(records.begin(), records.end(), id, [](const auto& row, auto key) { return row.id < key; });
            return at != records.end() && at->id == id ? &*at : nullptr;
        }) : shadow.actor_reader();
        auto births = own || shadow.actor_changes().empty()
            ? std::map<sim::EntityId, const sim::galactic::CensusObject*>{} : shadow.created_objects();
        if (own) for (const auto id : *own) births.emplace(id, batch.object(id));
        const auto matches = [&](sim::EntityId id) {
            ++visited;
            if (removed(id)) return false;
            const auto* row = actor(id);
            if (!row)
                if (const auto born = births.find(id); born != births.end()) row = born->second;
            // A fleet that this batch of a replay has merged away is in the found world still; the live batch has lost it.
            return row && !row->dead && !row->delete_pending && row->current_type == type->id && (!own || batch.object(id));
        };
        sim::EntityId newest{};
        const auto born = [&](sim::EntityId id) { if (id > newest && births.contains(id) && matches(id)) newest = id; };
        if (own) for (const auto id : *own) born(id);
        else for (const auto& change : shadow.actor_changes()) born(change.actor);
        if (!newest) {
            for (auto row = records.rbegin(); row != records.rend(); ++row)
                if (matches(row->id)) { newest = row->id; break; }
        }
        batch.note_query_work(visited * auth::host_record_visit_units);
        if (!newest) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, newest}}});
    });
}

static void add_galactic_contested_check_rule(GalacticWorldImmediateRules& rules);

// WGCH-223: galactic Activate_Ability over the story batch. The object is a fleet in orbit, or a ship of one: each ship (of
// the named type, for a fleet) is deployed to the fleet's planet when the batch publishes.
void add_galactic_activate_ability_rule(GalacticWorldImmediateRules& rules) {
    using Values = core::Result<auth::ValueList>;
    add_galactic_contested_check_rule(rules);
    rules.verbs.emplace("galactic.story_activate_ability", [](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* object = args.empty() ? nullptr : std::get_if<auth::Handle>(&args.front().data);
        if (!object || object->kind != script::foc::handle_game_object || args.size() > 2)
            return Values::failure(problem("Activate_Ability requires a game object and at most one object type"));
        const auto* type = args.size() == 2 ? std::get_if<auth::Handle>(&args[1].data) : nullptr;
        const sim::galactic::Fleet* fleet = batch.fleet(object->id);
        const sim::galactic::CensusObject* actor = nullptr;
        if (!fleet) {
            actor = batch.object(object->id);
            if (!actor) actor = batch.shadow().created_object(object->id);
            if (actor && actor->container && actor->container != actor->id) fleet = batch.fleet(actor->container);
        }
        // The original logs these and goes on: the answer is the warning, never a script fault.
        const auto warn = [](const char* text) { return Values::success({auth::Value{std::string(text)}}); };
        if (actor && (actor->dead || actor->delete_pending)) return Values::success({});
        if (!fleet) {
            if (actor && actor->planet && actor->container == actor->planet)
                return warn("Activate_Ability: the unit is landed. Must be in orbit to activate abilities.");
            // Carried inside a transport, here or in transit: the parent is neither a planet nor a fleet, so nothing deploys.
            if (actor && actor->container && actor->container != actor->id) return Values::success({});
            return warn("Activate_Ability: the unit is not at a planet.");
        }
        if (fleet->motion.transit || !fleet->orbit) return warn("Activate_Ability: the unit is not at a planet.");
        std::vector<sim::EntityId> units;
        if (actor) units.push_back(actor->id);
        else for (const auto& member : fleet->members) {
            const auto* row = batch.object(member.id);
            if (!row) row = batch.shadow().created_object(member.id);
            if (row && (!type || row->original_type == type->id)) units.push_back(member.id);
        }
        const auto owner = fleet->owner;
        const auto planet = fleet->orbit;
        for (const auto unit : units)
            batch.on_publish([owner, unit, planet](sim::galactic::GalacticSession& world) {
                return world.deploy_script_ability(owner, unit, planet);
            }, 1, [owner, unit, planet](const sim::galactic::NativeEffect& effect) {
                return effect.kind == sim::galactic::NativeEffectKind::script_deploy && journal_field(effect, 0, 4) == owner
                    && journal_field(effect, 4, 8) == unit && journal_field(effect, 12, 8) == planet;
            });
        return Values::success({});
    });
}

// GA-06 / WGCH-160: Set_Check_Contested_Space(flag) brackets a script's Activate_Ability, so it is staged in the same
// publication order as the deploy.
static void add_galactic_contested_check_rule(GalacticWorldImmediateRules& rules) {
    using Values = core::Result<auth::ValueList>;
    rules.verbs.emplace("galactic.story_contested_check", [](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 2 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto* enabled = args.size() == 2 ? std::get_if<bool>(&args[1].data) : nullptr;
        if (!object || object->kind != script::foc::handle_game_object || !enabled)
            return Values::failure(problem("Set_Check_Contested_Space requires a game object and a Boolean"));
        batch.on_publish([actor = object->id, flag = *enabled](sim::galactic::GalacticSession& world) {
            return world.set_script_contested_check(actor, flag);
        }, 1, [actor = object->id, flag = *enabled](const sim::galactic::NativeEffect& effect) {
            constexpr std::uint64_t contested = 2; // the entry's operation
            return effect.kind == sim::galactic::NativeEffectKind::ability_lifecycle && journal_field(effect, 0, 1) == contested
                && journal_field(effect, 1, 8) == actor && journal_field(effect, 9, 1) == (flag ? 1U : 0U);
        });
        return Values::success({});
    });
}

// GA-25: a script's planet Change_Owner is the planet-faction change of WST-42, staged in the story batch so that what
// the script creates next at that planet finds it cleared and owned. A string answer is a script warning.
void add_galactic_owner_rule(GalacticWorldImmediateRules& rules) {
    using Values = core::Result<auth::ValueList>;
    rules.verbs.emplace("galactic.story_change_owner", [](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 2 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto* player = args.size() == 2 ? std::get_if<auth::Handle>(&args[1].data) : nullptr;
        if (!object || object->kind != script::foc::handle_game_object || !player || player->kind != script::foc::handle_player)
            return Values::failure(problem("Change_Owner -- invalid type for parameter 1.  Expected a player."));
        auto& shadow = batch.shadow();
        if (!shadow.planet(object->id)) {
            const auto* actor = batch.object(object->id);
            if (!actor || actor->dead || actor->delete_pending)
                return Values::success({auth::Value::text("Change_Owner -- this object is dead!")});
            return Values::failure(problem("Change_Owner: only a planet's owner change is supported in galactic story scripts"));
        }
        const auto owner = static_cast<sim::galactic::PlayerId>(player->id);
        const auto previous = shadow.script_planet_owner(object->id).value_or(shadow.planet(object->id)->owner);
        if (auto staged = shadow.stage_script_planet_owner(object->id, owner, sim::galactic::NativeEffectKind::story_reward,
                story_planet_site_journal(owner, object->id), story_planet_departure_journal(previous, object->id)); !staged)
            return Values::failure(staged.error());
        return Values::success({});
    });
    rules.queries.emplace("galactic.story_starbase_level", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* planet = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto level = planet ? batch.shadow().script_starbase_level(planet->id) : std::nullopt;
        if (!level) return Values::success({});
        return Values::success({auth::Value::number(script::numeric::LuaNumber(static_cast<int>(*level)))});
    });
    rules.queries.emplace("galactic.story_planet_owner", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* planet = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto owner = planet ? batch.shadow().script_planet_owner(planet->id) : std::nullopt;
        if (!owner) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_player, *owner}}});
    });
}

// WST-98 (legacy #6826): Assemble_Fleet over the story batch's own view, so a unit spawned earlier in the same step is live. The rule
// itself is foc::assemble_fleet, shared with the AI's scripts. A refused call leaves the batch as it was.
void add_galactic_assemble_rule(GalacticWorldImmediateRules& rules) {
    using Values = core::Result<auth::ValueList>;
    struct World final : script::foc::FleetAssemblyWorld {
        GalacticWorldBatch& batch;
        explicit World(GalacticWorldBatch& owner) : batch(owner) {}
        // The batch's rows: the completed world's, with this step's creations and lifts.
        const sim::galactic::CensusObject* object(sim::EntityId id, sim::galactic::FleetId into) const override { return batch.object(id, into); }
        const sim::galactic::Fleet* fleet(sim::galactic::FleetId id, sim::galactic::FleetId into) const override { return batch.fleet(id, into); }
        bool planet(sim::EntityId id) const override { return batch.shadow().planet(id) != nullptr; }
        core::Result<Receipt> lift(sim::galactic::PlayerId player, sim::EntityId unit, sim::galactic::FleetId into) override {
            return batch.lift(player, unit, into);
        }
        core::Result<Receipt> merge(sim::galactic::PlayerId player, const sim::galactic::MergeFleets& order) override {
            return batch.order_fleet(player, order);
        }
    };
    rules.verbs.emplace("galactic.assemble_fleet", [](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto before = batch.shadow();
        World world(batch);
        const auto assembled = script::foc::assemble_fleet(world, args);
        if (!assembled) { batch.shadow() = before; return Values::failure(assembled.error()); }
        if (!assembled.value()) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, *assembled.value()}}});
    });
}

namespace {
namespace gc = sim::galactic;
struct FleetMoveStep {
    bool finished{};
    std::string warning{}; // "no_path" or "not_at_planet"; empty for none
    gc::PlanetId from{}, to{};
};
bool fleet_live(const gc::Fleet* fleet) { return fleet && !fleet->members.empty(); }
// A story movement block's third word: its destination planet in the low 24 bits, and in the high 8 the low byte of its
// fleet's retreat count when the block began (WST-132). Zero: finished at set-up.
constexpr std::uint32_t block_destination_mask = 0xFF'FFFF;
constexpr unsigned block_retreat_shift = 24;
std::uint8_t retreat_mark(const gc::Fleet& fleet) { return static_cast<std::uint8_t>(fleet.retreats); }
bool retreated_since(const gc::Fleet& fleet, std::uint32_t block) {
    return block && retreat_mark(fleet) != static_cast<std::uint8_t>(block >> block_retreat_shift);
}
const gc::ObserverPlayer* observer_player(const gc::GalacticSnapshot& snapshot, gc::PlayerId player) {
    if (!snapshot.observer()) return nullptr;
    for (const auto& row : snapshot.observer()->players) if (row.player == player) return &row;
    return nullptr;
}
bool players_allied(const gc::GalacticSnapshot& snapshot, gc::PlayerId player, gc::PlayerId other) {
    if (player == other) return true;
    if (const auto* control = snapshot.control())
        for (const auto& row : control->relations) if (row.player == player && row.other == other) return row.allied;
    const auto* observer = observer_player(snapshot, player);
    return observer && std::find(observer->allies.begin(), observer->allies.end(), other) != observer->allies.end();
}
// A block that ends with its fleet in orbit re-enters the orbit: the journaled orbit test an arriving fleet runs, which raises the
// space battle when the owner has an enemy there, puts the fleet at the end of the orbit list and tells the story of the link
// (WST-31).
core::Result<FleetMoveStep> reenter_orbit(GalacticWorldBatch& batch, const gc::GalacticSnapshot& snapshot,
    const gc::Fleet& fleet, FleetMoveStep finished) {
    using Result = core::Result<FleetMoveStep>;
    const auto* movement = snapshot.movement();
    if (!movement) return Result::success(finished);
    const auto row = std::find_if(movement->access.begin(), movement->access.end(),
        [&](const auto& at) { return at.player == fleet.owner && at.planet == fleet.orbit; });
    if (row == movement->access.end() || !row->accessible) return Result::success(finished);
    auto conflict = batch.world().story_orbit_conflict(snapshot, fleet);
    if (!conflict) return Result::failure(conflict.error());
    if (conflict.value()) batch.hold_movement();
    batch.on_publish([owner = fleet.owner, id = fleet.id, orbit = fleet.orbit](gc::GalacticSession& world) {
        const auto fleets = world.snapshot()->fleets();
        const auto live = std::find_if(fleets.begin(), fleets.end(), [&](const auto& at) { return at.id == id; });
        if (live == fleets.end() || live->owner != owner || live->orbit != orbit || live->motion.transit) return core::Result<void>::success();
        // The step's conflict tail is over when the story scripts run, so the next one starts the battle (#11580).
        const sim::InlineExecutor executor; // the access rows do not depend on it
        return world.recheck_native_orbit_for_next_step(owner, id, executor);
    }, 1, [id = fleet.id](const gc::NativeEffect& effect) {
        return effect.kind == gc::NativeEffectKind::orbit_recheck && journal_field(effect, 4, 8) == id;
    });
    return Result::success(finished);
}
// WST-57: one service of a story movement block, read from the batch's view of the world: a gone fleet, a fleet at its destination,
// no path or a refused hop finish it; a fleet in transit, or any battle pending, holds it; otherwise the next hop is ordered as a
// staged fleet move (one planet, or through a row of occupied planets for a mover that benefits from corruption).
// `block`: the block's third word, or zero for its first service, at Move_To; a fleet that is not at a planet then finishes it
// (later services wait for the hop in flight). An orbital retreat of the fleet since the block began finishes it (WST-132).
core::Result<FleetMoveStep> step_fleet_move(GalacticWorldBatch& batch, gc::FleetId id, gc::PlanetId destination,
    const std::function<bool()>& conflict_pending, std::uint32_t block) {
    using Result = core::Result<FleetMoveStep>;
    const bool setup = !block;
    const auto* fleet = batch.fleet(id);
    if (!fleet_live(fleet) || retreated_since(*fleet, block)) return Result::success({true});
    if (!setup && fleet->motion.transit) return Result::success({false});
    // #12995: a replay has made the hop, or the orbit test of a block that ends, already; no battle held the block then, though the
    // orbit test may have raised one.
    const auto recorded = batch.repeated_hop(id);
    if (!recorded && (batch.movement_conflict_pending() || (conflict_pending && conflict_pending()))) return Result::success({false});
    if (fleet->motion.transit || !fleet->orbit) return Result::success({true, "not_at_planet", fleet->orbit, destination});
    const auto snapshot = batch.found_world();
    if (!snapshot) return Result::failure(problem("Move_To: the galaxy is not available"));
    if (fleet->orbit == destination) return reenter_orbit(batch, *snapshot, *fleet, {true});
    const auto* graph = batch.world().graph();
    if (!graph) return Result::failure(problem("Move_To: the galaxy has no planet graph"));
    const auto owner = fleet->owner;
    const auto* mover = observer_player(*snapshot, owner);
    const bool multiplayer = snapshot->victory() && snapshot->victory()->context.multiplayer;
    // Lua Move_To uses the original's most permissive path mode: hostile, neutral and defended planets all pass.
    gc::PathOptions options;
    options.ai_player = mover && mover->ai; options.multiplayer = multiplayer;
    options.benefits_from_corruption = mover && mover->benefits_from_corruption;
    options.allow_neutral = options.allow_hostile = options.allow_defended = true;
    options.allow_bad_final = options.allow_bad_if_no_force = true;
    options.ai_restrictions = false;
    const auto* movement = snapshot->movement();
    std::vector<gc::PathPlanet> access;
    for (const auto& node : graph->nodes()) {
        gc::PathPlanet row; row.id = node.id;
        if (!options.ai_player && !multiplayer && snapshot->observer()) {
            const auto& records = snapshot->observer()->records;
            const auto record = std::find_if(records.begin(), records.end(),
                [&](const auto& at) { return at.player == owner && at.planet == node.id; });
            row.revealed = record != records.end() && record->discovered;
            if (movement) {
                const auto permitted = std::find_if(movement->access.begin(), movement->access.end(),
                    [&](const auto& at) { return at.player == owner && at.planet == node.id; });
                row.revealed = row.revealed && (permitted == movement->access.end() || permitted->accessible);
            }
        }
        access.push_back(row);
    }
    batch.note_query_work(access.size() * auth::host_record_visit_units);
    auto path = gc::find_planet_path(*graph, fleet->orbit, destination, access, options);
    if (!path) return Result::failure(path.error());
    const auto& planets = path.value().planets;
    // #12995: a recorded hop straight to the block's destination is this block's, whatever path is known now; any other one has to be
    // the hop that the block would order, planet by planet (#13600), and says nothing for a block without a path.
    const bool repeated = recorded && *recorded == destination;
    if (planets.size() < 2 && !repeated) return reenter_orbit(batch, *snapshot, *fleet, {true, "no_path", fleet->orbit, destination});
    const auto occupant = [&](gc::PlanetId planet) -> gc::PlayerId {
        if (const auto* control = snapshot->control())
            for (const auto& row : control->state) if (row.planet == planet) return row.orbital_player;
        return {};
    };
    std::vector<gc::PlanetId> hop{fleet->orbit, repeated ? *recorded : planets[1]};
    // A mover that benefits from corruption passes an intermediate planet another player holds; the world bills the bribe
    // when the order names the planet beyond, so the leg runs on to the first free planet, its own or the destination.
    if (!repeated && options.benefits_from_corruption && planets[1] != destination) {
        const auto held = [&](gc::PlanetId planet) { const auto by = occupant(planet); return by && by != owner; };
        if (held(planets[1]))
            for (std::size_t index = 2; index < planets.size(); ++index) {
                hop.push_back(planets[index]);
                if (planets[index] == destination || !held(planets[index])) break;
            }
    }
    // WGM-218: the block orders one hop as a move-to-object, planet centre to planet centre; a run through held planets is
    // a route.
    const bool straight = hop.size() == 2;
    auto ordered = batch.order_fleet(owner, gc::MoveFleet{id, std::move(hop), {}, false, {}, straight});
    if (!ordered) return Result::failure(ordered.error());
    return Result::success({!ordered.value().admitted});
}
auth::ValueList step_values(auth::Value first, const FleetMoveStep& step) {
    auth::ValueList out{std::move(first)};
    if (!step.warning.empty()) {
        out.push_back(auth::Value::text(step.warning));
        out.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, step.from}});
        out.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, step.to}});
    }
    return out;
}
} // namespace

// WST-57: galactic Move_To on a fleet answers a movement block (the fleet and its destination, nothing else: every service
// reads the rest from the world) and orders its first hop; IsFinished services the block; Result answers the fleet while it
// lives. Invade answers the enemy planet a fleet orbits and every transport of the fleet; its binding orders the landing.
void add_galactic_fleet_move_rules(GalacticWorldImmediateRules& rules, std::function<bool()> conflict_pending) {
    using Values = core::Result<auth::ValueList>;
    const auto object_of = [](const auth::Value& value) -> std::optional<std::uint64_t> {
        const auto* handle = std::get_if<auth::Handle>(&value.data);
        return handle && handle->kind == script::foc::handle_game_object ? std::optional(handle->id) : std::nullopt;
    };
    const auto live_object = [](const GalacticWorldBatch& batch, std::uint64_t id) {
        if (fleet_live(batch.fleet(id))) return true;
        const auto* row = batch.object(id);
        if (row) return !row->dead && !row->delete_pending && !batch.shadow().script_removed(id);
        if (batch.departing(id)) return true;
        return batch.shadow().created_object(id) != nullptr || batch.shadow().planet(id) != nullptr;
    };
    rules.verbs.emplace("galactic.story_move", [conflict_pending, object_of, live_object](GalacticWorldBatch& batch,
            const auth::ValueList& args) -> Values {
        const auto self = args.empty() ? std::nullopt : object_of(args[0]);
        if (!self) return Values::failure(problem("Move_To requires a game object"));
        if (!live_object(batch, *self)) return Values::success({});
        if (args.size() != 2)
            return Values::failure(problem("Move_To -- invalid number of parameters.  Expected 1, got " + std::to_string(args.size() - 1) + "."));
        const auto* aimed = std::get_if<auth::Handle>(&args[1].data);
        const auto target = aimed && aimed->kind == handle_story_ai_target ? std::optional(aimed->id) : object_of(args[1]);
        if (!target || !batch.shadow().planet(*target))
            return Values::failure(problem("Move_To -- invalid type for parameter 1.  Expected planet."));
        if (!fleet_live(batch.fleet(*self)))
            return Values::failure(problem("Move_To -- this function is only valid on fleets."));
        if (*target > block_destination_mask)
            return Values::failure(problem("Move_To: the destination's identity is outside the block's range"));
        const auto began = retreat_mark(*batch.fleet(*self));
        auto step = step_fleet_move(batch, *self, *target, conflict_pending, 0);
        if (!step) return Values::failure(step.error());
        // A block that finishes at its set-up (no hop: already there, no path, a refused order, not at a planet) stays finished:
        // its destination is kept as none.
        const auto kept = step.value().finished ? 0U
            : static_cast<std::uint32_t>(*target) | static_cast<std::uint32_t>(began) << block_retreat_shift;
        return Values::success(step_values(auth::Value{auth::Handle{handle_story_movement, *self, kept}}, step.value()));
    });
    rules.verbs.emplace("galactic.story_move_poll", [conflict_pending](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* block = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        if (!block || block->kind != handle_story_movement) return Values::failure(problem("IsFinished requires a movement block"));
        if (!block->aux) return Values::success({auth::Value{true}});
        auto step = step_fleet_move(batch, block->id, block->aux & block_destination_mask, conflict_pending, block->aux);
        if (!step) return Values::failure(step.error());
        return Values::success(step_values(auth::Value{step.value().finished}, step.value()));
    });
    rules.queries.emplace("galactic.story_move_fleet", [](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto* block = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        if (!block || block->kind != handle_story_movement) return Values::failure(problem("Result requires a movement block"));
        const auto* fleet = batch.fleet(block->id);
        if (!fleet_live(fleet) || retreated_since(*fleet, block->aux)) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, block->id}}});
    });
    // GA-26: a fleet created earlier in this step is still absent from the published snapshot.
    rules.queries.emplace("galactic.story_fleet_position", [object_of](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto id = args.size() == 1 ? object_of(args.front()) : std::nullopt;
        if (!id) return Values::failure(problem("fleet position requires an object"));
        const auto* fleet = batch.fleet(*id);
        if (!fleet_live(fleet) || batch.shadow().script_removed(*id)) return Values::success({});
        const auto& p = fleet->motion.position;
        return Values::success({auth::Value::number(script::numeric::from_fixed(p.x)),
            auth::Value::number(script::numeric::from_fixed(p.y)), auth::Value::number(script::numeric::from_fixed(p.z))});
    });
    // GA-06: where an object of this step is: nothing for a dead or unknown one, else true and the planet it is at, if any.
    rules.queries.emplace("galactic.story_object_planet", [object_of, live_object](const GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto self = args.size() == 1 ? object_of(args[0]) : std::nullopt;
        if (!self) return Values::failure(problem("Get_Planet_Location requires an object"));
        if (batch.shadow().script_removed(*self) || !live_object(batch, *self)) return Values::success({});
        gc::PlanetId at{};
        if (const auto* fleet = batch.fleet(*self)) at = fleet->motion.transit ? gc::PlanetId{} : fleet->orbit;
        else if (const auto* row = batch.object(*self)) at = row->planet;
        else if (const auto* created = batch.shadow().created_object(*self)) at = created->planet;
        else if (const auto* leaving = batch.departing(*self); leaving && leaving->object) at = leaving->object->planet;
        auth::ValueList answer{auth::Value{true}};
        if (at) answer.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, at}});
        return Values::success(std::move(answer));
    });
    rules.verbs.emplace("galactic.story_invade", [object_of, live_object](GalacticWorldBatch& batch, const auth::ValueList& args) -> Values {
        const auto self = args.size() == 1 ? object_of(args[0]) : std::nullopt;
        if (!self) return Values::failure(problem("Invade requires a game object"));
        if (!live_object(batch, *self)) return Values::success({});
        const auto* fleet = batch.fleet(*self);
        if (!fleet_live(fleet)) return Values::failure(problem("Invade -- this function is only valid on fleets."));
        const auto warn = [](std::string text) { return Values::success({auth::Value::text(std::move(text))}); };
        const auto* planet = !fleet->motion.transit && fleet->orbit ? batch.shadow().planet(fleet->orbit) : nullptr;
        if (!planet) return warn("Invade -- this fleet is not at a planet.  Cannot initiate invasion.");
        const auto snapshot = batch.found_world();
        if (!snapshot) return Values::failure(problem("Invade: the galaxy is not available"));
        const auto holder = batch.planet_owner(planet->id);
        if (!holder || players_allied(*snapshot, fleet->owner, holder))
            return warn("Invade -- fleet owner is not an enemy of the planet's owner.  Cannot initiate invasion");
        std::vector<auth::Value> transports;
        GalacticScriptOrder order; order.call = "INVADE"; order.planet = planet->id;
        if (const auto& control = snapshot->fleet_control())
            for (const auto& member : fleet->members) {
                const auto trait = std::find_if(control->types.begin(), control->types.end(), [&](const auto& row) { return row.type == member.type; });
                if (trait == control->types.end() || !trait->transport) continue;
                transports.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, member.id}});
                order.transports.push_back(member.id);
            }
        if (transports.empty()) return warn("Invade -- fleet contains no land units.  Cannot initiate invasion");
        if (auto kept = batch.keep_order_entry(order); !kept) return Values::failure(kept.error());
        return Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, planet->id}}, auth::Value{std::move(transports)}});
    });
}

void add_galactic_object_world_rules(GalacticWorldImmediateRules& rules, std::shared_ptr<const GalacticObjectQueryCatalog> shared_catalog,
    const sim::PartitionExecutor& executor, std::shared_ptr<const GalacticObjectPerception> perception, std::uint32_t logical_fps,
    std::vector<std::pair<std::string, sim::galactic::PlanetId>> planets,
    std::shared_ptr<const GalacticScriptWorld> script_world) {
    using Values = core::Result<auth::ValueList>;
    if (perception) {
        // GOL-17: the equation's value from the completed world. A name, player or lookup it cannot answer is a script error
        // of the asking thread, never a made-up number.
        std::map<sim::galactic::PlanetId, std::string> planet_types;
        for (const auto& [name, id] : planets) planet_types.emplace(id, upper_text(name));
        rules.queries.emplace("galactic.perception", [perception = std::move(perception), shared_catalog, logical_fps, planet_types = std::move(planet_types),
                                                         script_world = std::move(script_world)](const GalacticWorldBatch& batch,
                                                                                           const auth::ValueList& args) -> Values {
            const auto* name = args.empty() ? nullptr : std::get_if<std::string>(&args[0].data);
            const auto* player = args.size() < 2 ? nullptr : std::get_if<auth::Handle>(&args[1].data);
            if (!name || !player || player->kind != script::foc::handle_player)
                return Values::failure(problem("EvaluatePerception expects a name and a player"));
            std::optional<sim::galactic::PlanetId> target;
            if (args.size() > 2) {
                const auto* object = std::get_if<auth::Handle>(&args[2].data);
                if (!object || object->kind != script::foc::handle_game_object)
                    return Values::failure(problem("EvaluatePerception: parameter 3 is not a game object"));
                // A planet is itself; any other object stands for the planet it is on.
                const auto snapshot = batch.found_world();
                const auto planets = snapshot->planets();
                if (std::any_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == object->id; })) target = object->id;
                else for (const auto& actor : snapshot->actor_records())
                    if (actor.id == object->id) { target = actor.planet; break; }
                if (!target) return Values::failure(problem("EvaluatePerception: parameter 3 is not an object of the galaxy"));
            }
            const auto snapshot = batch.found_world();
            std::string why;
            std::uint64_t visited = 0;
            std::optional<GalacticScriptView> general;
            if (script_world) general.emplace(*script_world, snapshot);
            const auto value = perception->evaluate(*name, static_cast<sim::galactic::PlayerId>(player->id), target, *snapshot,
                batch.world().setup().seed, why, visited, nullptr, &shared_catalog->names, logical_fps, &planet_types,
                general ? &*general : nullptr);
            batch.note_query_work(visited * auth::host_record_visit_units);
            if (!value) {
                auto error = problem("EvaluatePerception(" + *name + "): " + why);
                error.code = std::string(auth::codes::unsupported_api);
                return Values::failure(std::move(error));
            }
            return Values::success({auth::Value::number(*value)});
        });
    }
    add_galactic_despawn_rule(rules);
    for (const std::string name : {"galactic.object_find_all", "galactic.object_valid", "galactic.object_type",
                                   "galactic.object_owner", "galactic.object_planet"}) {
        rules.queries.emplace(name, [shared_catalog, &executor, name](const GalacticWorldBatch& batch, const auth::ValueList& args) {
            const auto* handle = args.size() == 1 ? std::get_if<auth::Handle>(&args.front().data) : nullptr;
            if (handle && handle->kind == script::foc::handle_game_object) {
                if (batch.shadow().planet(handle->id)) {
                    if (name == "galactic.object_valid") return Values::success({auth::Value{true}});
                    if (name == "galactic.object_owner") {
                        const auto owner = batch.planet_owner(handle->id);
                        return owner ? Values::success({auth::Value{auth::Handle{script::foc::handle_player, owner}}}) : Values::success({});
                    }
                }
                if (name != "galactic.object_find_all") {
                    const auto* actor = batch.shadow().script_removed(handle->id) ? nullptr : batch.object(handle->id);
                    if (!actor && !batch.shadow().script_removed(handle->id)) actor = batch.shadow().created_object(handle->id);
                    if (!actor) if (const auto* leaving = batch.departing(handle->id); leaving && leaving->object) actor = &*leaving->object;
                    const std::span<const sim::galactic::CensusObject> one = actor
                        ? std::span<const sim::galactic::CensusObject>(actor, 1) : std::span<const sim::galactic::CensusObject>{};
                    return query_galactic_object_view(name, args, one, *shared_catalog, executor);
                }
            }
            if (name == "galactic.object_find_all") return batch_find_all(batch, args, *shared_catalog, executor);
            // The other queries name one object; without a game object handle the view only refuses the call.
            return query_galactic_object_view(name, args, {}, *shared_catalog, executor);
        });
    }
}

core::Result<std::shared_ptr<const GalacticObjectScripts>> GalacticObjectScripts::load(
    const vfs::Vfs& files, std::span<const std::pair<sim::galactic::TypeId, std::string>> scripts,
    std::span<const std::pair<sim::galactic::TypeId, std::string>> type_names) {
    using Result = core::Result<std::shared_ptr<const GalacticObjectScripts>>;
    auto out = std::make_shared<GalacticObjectScripts>();
    for (const auto& [type, name] : type_names) out->type_names_.emplace(type, name);
    if (std::none_of(scripts.begin(), scripts.end(), [](const auto& row) { return !trimmed(row.second).empty(); }))
        return Result::success(std::move(out));
    auto assets = files.enumerate("data/scripts", ".lua");
    if (!assets) return Result::failure(assets.error());
    // Every module of the searched folders is pinned, not only those a literal require names: a script may build the name.
    std::vector<std::string> prefixes;
    for (const auto directory : object_script_directories) prefixes.push_back(lower(directory));
    for (const auto& asset : assets.value()) {
        const auto& path = asset.canonical_path;
        if (std::none_of(prefixes.begin(), prefixes.end(), [&](const std::string& prefix) { return path.starts_with(prefix); })) continue;
        if (out->modules_.contains(path)) continue;
        auto script = script::read_script(files, path);
        if (!script) return Result::failure(script.error());
        out->modules_.emplace(path, std::move(script).value());
    }
    admit_parent_requires(files, out->modules_, object_script_directories);
    std::set<sim::galactic::TypeId> seen_types;
    for (const auto& [type, authored] : scripts) {
        auto name = trimmed(authored);
        if (name.empty()) continue;
        auto path = lower("data/scripts/gameobject/" + name);
        if (!path.ends_with(".lua")) path += ".lua";
        if (!type || !seen_types.insert(type).second) return Result::failure(problem("object scripts require unique nonzero type identities"));
        if (!out->modules_.contains(path)) {
            out->notes_.push_back("Lua_Script " + name + " has no mounted GameObject module");
            continue;
        }
        out->types_.emplace(type, std::move(path));
    }
    if (!out->types_.empty()) {
        auto perception = GalacticObjectPerception::load(files);
        if (!perception) return Result::failure(perception.error());
        for (const auto& note : perception.value()->notes()) out->notes_.push_back("perception equations: " + note);
        out->perception_ = std::move(perception).value();
    }
    return Result::success(std::move(out));
}

core::Result<std::shared_ptr<const GalacticObjectScripts>> load_world_object_scripts(
    const vfs::Vfs& files, const data::Catalog& catalog, const CampaignSetupPlan& plan) {
    using Result = core::Result<std::shared_ptr<const GalacticObjectScripts>>;
    std::vector<FleetTypeBinding> bindings(plan.type_bindings().begin(), plan.type_bindings().end());
    auto next = bindings.empty() ? sim::galactic::TypeId{} : bindings.back().id;
    for (const auto& location : plan.locations()) if (location.planet) {
        if (next == std::numeric_limits<sim::galactic::TypeId>::max())
            return Result::failure(problem("planet object type identity exhausted"));
        bindings.push_back({++next, location.original_type});
    }
    return load_world_object_scripts(files, catalog, bindings);
}

core::Result<std::shared_ptr<const GalacticObjectScripts>> load_world_object_scripts(
    const vfs::Vfs& files, const data::Catalog& catalog, std::span<const FleetTypeBinding> bindings) {
    using Result = core::Result<std::shared_ptr<const GalacticObjectScripts>>;
    const auto types = units::galactic_type_table(catalog, true);
    std::vector<std::pair<sim::galactic::TypeId, std::string>> scripts, names;
    StockNameSkips skips;
    for (const auto& binding : bindings) {
        auto resolved = resolve_stock_name(catalog, binding.original_type, data::Category::game_object, "object script type", skips);
        if (!resolved) return Result::failure(resolved.error());
        if (!resolved.value()) continue;
        auto source = units::resolve_initial_galactic_type(types, binding.original_type);
        if (!source) return Result::failure(source.error());
        auto object = resolve_stock_name(catalog, source.value().name, data::Category::game_object, "object script type", skips);
        if (!object) return Result::failure(object.error());
        if (!object.value()) continue;
        if (const auto* value = object.value()->value("Lua_Script")) {
            data::tag_trace::used(value->value);
            if (!trimmed(value->value.raw_text).empty()) {
                scripts.emplace_back(binding.id, value->value.raw_text);
                names.emplace_back(binding.id, source.value().name);
            }
        }
    }
    return GalacticObjectScripts::load(files, scripts, names);
}

std::string GalacticObjectScripts::fingerprint() const {
    std::string text = "eawr-galactic-object-scripts-v2";
    const auto field = [&](std::string_view value) { text += std::to_string(value.size()) + ":"; text += value; };
    for (const auto& [path, script] : modules_) {
        field(path);
        const auto digest = script::program_digest(script);
        field(std::string_view(reinterpret_cast<const char*>(digest.data()), digest.size()));
    }
    for (const auto& [type, module] : types_) { field(std::to_string(type)); field(module); }
    field(perception_ ? perception_->digest() : std::string_view{});
    return core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

std::vector<std::string> GalacticStoryScripts::subplots_of(std::span<const std::uint64_t> instances) const {
    std::vector<std::string> out;
    for (const auto& entry : entries_)
        if (std::find(instances.begin(), instances.end(), entry.instance) != instances.end()) out.push_back(entry.subplot);
    return out;
}

core::Result<auth::ScriptScheduler> GalacticObjectScripts::create_scheduler(auth::SessionConfig config) const {
    // An uncaught error ends the failing thread or call of an object script, not the script.
    config.retire_on_lua_error = false;
    // Engine calls made before the error in the same resume stay applied (#9552); only the failing call's own output is discarded.
    config.preserve_output_on_lua_error = true;
    config.label = "object";
    config.script_directories.assign(object_script_directories.begin(), object_script_directories.end());
    auth::ModuleManifest manifest;
    for (const auto& [path, bytes] : modules_) {
        if (auto added = manifest.add(path, bytes); !added)
            return core::Result<auth::ScriptScheduler>::failure(added.error());
    }
    if (auto added = manifest.add(weighted_list_module, std::string(weighted_list_source)); !added)
        return core::Result<auth::ScriptScheduler>::failure(added.error());
    if (auto added = manifest.add(story_random::distribution_module, std::string(story_random::distribution_source)); !added)
        return core::Result<auth::ScriptScheduler>::failure(added.error());
    return auth::ScriptScheduler::create(std::move(config), std::move(manifest));
}

core::Result<std::vector<auth::ScriptDiagnostic>> GalacticObjectScripts::reconcile(
    auth::ScriptScheduler& scheduler, std::span<const sim::galactic::CensusObject> actors,
    const sim::PartitionExecutor& executor) const {
    auto objects = attachments(actors, executor);
    if (!objects) return core::Result<std::vector<auth::ScriptDiagnostic>>::failure(objects.error());
    return scheduler.reconcile_objects(std::move(objects).value());
}

core::Result<std::vector<auth::ObjectScript>> GalacticObjectScripts::attachments(
    std::span<const sim::galactic::CensusObject> actors, const sim::PartitionExecutor& executor) const {
    // Actor identities are session-unique. Reserve a separate RNG/instance
    // namespace from the AI and story hosts for each retained actor.
    constexpr std::uint64_t first_object_instance = instance_base;
    std::vector<std::optional<auth::ObjectScript>> proposals(actors.size());
    const auto prepared = executor.execute_phase("galactic-object-script-attachments", sim::tick_partition_count,
        [&](std::size_t partition) {
            const auto range = sim::partition_range(partition, actors.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto& actor = actors[index];
                if (!actor.id || actor.dead || actor.delete_pending || !actor.current_type) continue;
                const auto script = types_.find(actor.current_type);
                if (script == types_.end()) continue;
                proposals[index] = auth::ObjectScript{{script::foc::handle_game_object, actor.id}, actor.id,
                    first_object_instance + actor.id, script->second};
            }
        });
    if (!prepared) return core::Result<std::vector<auth::ObjectScript>>::failure(prepared.error());
    std::vector<auth::ObjectScript> objects;
    for (auto& proposal : proposals) if (proposal) objects.push_back(std::move(*proposal));
    return core::Result<std::vector<auth::ObjectScript>>::success(std::move(objects));
}

// #9050: the script behind an object script diagnostic: its module and the type's XML name. The object id and the tick are
// kept in the row's own fields (publish_object_script_diagnostics names them). Log text only: deterministic, never saved or
// hashed.
void GalacticObjectScripts::describe_diagnostics(std::vector<auth::ScriptDiagnostic>& rows,
    std::span<const sim::galactic::CensusObject> actors) const {
    for (auto& row : rows) {
        if (row.instance < instance_base) continue;
        const auto id = row.instance - instance_base;
        const auto actor = std::lower_bound(actors.begin(), actors.end(), id,
            [](const auto& value, std::uint64_t key) { return value.id < key; });
        std::string module, type_name;
        if (actor != actors.end() && actor->id == id) {
            if (const auto found = types_.find(actor->current_type); found != types_.end()) module = found->second;
            if (const auto found = type_names_.find(actor->current_type); found != type_names_.end()) type_name = found->second;
        }
        if (!module.empty() && row.message.starts_with(module)) continue; // a load failure already names its module
        row.message = (module.empty() ? std::string("object") : module) + " ("
            + (type_name.empty() ? std::string("unknown type") : type_name) + "): " + row.message;
    }
}

std::vector<core::Diagnostic> publish_object_script_diagnostics(std::span<const auth::ScriptDiagnostic> rows) {
    struct Group { std::size_t count{}; std::uint64_t instance{}, tick{}; };
    std::map<std::pair<std::string, std::string>, Group> counted;
    for (const auto& row : rows) {
        auto& group = counted[{row.code, row.message}];
        if (!group.count || row.instance < group.instance) { group.instance = row.instance; group.tick = row.tick; }
        ++group.count;
    }
    std::vector<core::Diagnostic> out;
    for (const auto& [text, group] : counted) {
        core::Diagnostic note; note.code = text.first;
        note.severity = text.first == "EAWR-SCRIPT-0216" || text.first == "EAWR-SCRIPT-0217"
            ? core::Severity::warning : core::Severity::error;
        std::string where;
        if (group.instance >= GalacticObjectScripts::instance_base)
            where = "object #" + std::to_string(group.instance - GalacticObjectScripts::instance_base) + " tick " + std::to_string(group.tick);
        if (group.count > 1) where = std::to_string(group.count) + " instances" + (where.empty() ? std::string{} : ", first " + where);
        note.message = "object script: " + text.second + (where.empty() ? std::string{} : " (" + where + ")");
        out.push_back(std::move(note));
    }
    return out;
}

core::Result<auth::ServiceReport> GalacticObjectScripts::service(
    auth::ScriptScheduler& scheduler, const std::uint64_t frame, const sim::PartitionExecutor& executor) const {
    using Result = core::Result<auth::ServiceReport>;
    if (auto clock = scheduler.set_galactic_frame(frame); !clock) return Result::failure(clock.error());
    std::optional<gc_profile::Scope> admission_scope(std::in_place, gc_profile::Phase::obj_admission);
    const auto attachments = scheduler.object_scripts();
    const auto active = scheduler.instances();
    struct Due { bool pump{}, first{}; std::optional<script::numeric::LuaNumber> rate; core::Diagnostic error; };
    std::vector<Due> due(attachments.size());
    const auto now = script::foc::tactical_ai_detail::mode_seconds(frame);
    const auto prepared = executor.execute_phase("galactic-object-script-admission", sim::tick_partition_count,
        [&](std::size_t partition) {
            const auto range = sim::partition_range(partition, attachments.size());
            for (auto index = range.begin; index < range.end; ++index) {
                const auto id = attachments[index].instance;
                if (!std::binary_search(active.begin(), active.end(), id)) continue;
                auto threads = scheduler.thread_slots(id);
                if (!threads) { due[index].error = threads.error(); continue; }
                if (std::none_of(threads.value().begin(), threads.value().end(), [](bool live) { return live; })) continue;
                auto rate = scheduler.read_global(id, "ServiceRate");
                auto last = scheduler.read_global(id, "LastService");
                if (!rate || !last) { due[index].error = !rate ? rate.error() : last.error(); continue; }
                const auto* period = rate.value() ? std::get_if<script::numeric::LuaNumber>(&rate.value()->data) : nullptr;
                const auto* previous = last.value() ? std::get_if<script::numeric::LuaNumber>(&last.value()->data) : nullptr;
                due[index].pump = period && (!previous || *period < now - *previous);
                if (due[index].pump) { due[index].first = !previous; due[index].rate = *period; }
            }
        });
    if (!prepared) return Result::failure(prepared.error());
    for (std::size_t index = 0; index < due.size(); ++index) {
        if (!due[index].error.code.empty()) return Result::failure(due[index].error);
        if (!due[index].pump) continue;
        const auto id = attachments[index].instance;
        auth::ScriptEvent event;
        event.key = {scheduler.completed_tick() + 1, auth::first_simulation_producer, id, 3};
        event.target = id; event.kind = auth::ScriptEvent::Kind::pump;
        if (auto submitted = scheduler.submit_event(event); !submitted) return Result::failure(submitted.error());
    }
    admission_scope.reset();
    auth::ServiceOptions options;
    options.time_tick = frame;
    options.host_paced = [](std::uint64_t) { return true; };
    auto result = gc_profile::timed(gc_profile::Phase::obj_service, [&] { return scheduler.service(executor, options); });
    if (!result) return result;
    const auto remaining = scheduler.instances();
    for (std::size_t index = 0; index < due.size(); ++index) {
        const auto id = attachments[index].instance;
        if (!due[index].pump || !std::binary_search(remaining.begin(), remaining.end(), id)) continue;
        auto threads = scheduler.thread_slots(id);
        if (!threads) return Result::failure(threads.error());
        if (std::any_of(threads.value().begin(), threads.value().end(), [](bool live) { return live; }))
            if (auto stamped = scheduler.stamp_galactic_object_service(id, due[index].first, *due[index].rate, now); !stamped)
                return Result::failure(stamped.error());
    }
    return result;
}

// GOL-18: the weighted list is Lua (weighted_list_source), run in every instance before its script. A host that did not admit the
// module binds nothing here.
static core::Result<void> register_weighted_lists(auth::ScriptScheduler& scheduler) {
    if (!scheduler.has_module(weighted_list_module)) return core::Result<void>::success();
    // The shim reports a length mismatch through this binding: a warning, never an error (the call goes on).
    if (auto added = scheduler.register_binding("EAWR_Weighted_List.Mismatch", [](auth::BindingContext& context, const auth::ValueList& arguments) {
            const auto* reason = arguments.size() == 1 ? std::get_if<std::string>(&arguments.front().data) : nullptr;
            context.report(auth::codes::script_warning, "WeightedTypeList.Parse: " + (reason != nullptr ? *reason : std::string("mismatch")));
            return core::Result<auth::ValueList>::success({});
        }); !added) return added;
    return scheduler.register_prelude(weighted_list_module);
}

// L-32: runs the object's in-range registrations of the calling script. The galaxy hosts no range query, so an object with a
// registration is refused by name and one without any does nothing.
static core::Result<void> register_service_wrapper(auth::ScriptScheduler& scheduler) {
    using Values = core::Result<auth::ValueList>;
    return scheduler.register_method(script::foc::handle_game_object, "Service_Wrapper",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        if (!object || object->kind != script::foc::handle_game_object)
            return Values::failure(problem("Service_Wrapper requires an object"));
        bool unavailable = false;
        auto serviced = context.service_proximities(*object, [&](const auth::ProximityQuery&) {
            unavailable = true;
            return std::vector<auth::Handle>{};
        });
        if (!serviced) return Values::failure(serviced.error());
        if (unavailable) {
            core::Diagnostic diagnostic; diagnostic.code = std::string(auth::codes::missing_api);
            diagnostic.message = "galactic object proximity service is unavailable";
            return Values::failure(std::move(diagnostic));
        }
        return Values::success({});
    });
}

// Debug sinks (PGDebug, NEW-L22): the engine writes them to its logs; here none writes a file. Two are not plain no-ops: they
// keep the message of a script that ends itself with the stock library's `ScriptError` (GOL-20, script_error_sinks).
static core::Result<void> register_debug_sinks(auth::ScriptScheduler& scheduler) {
    using Values = core::Result<auth::ValueList>;
    for (const std::string_view sink : {"_OuputDebug", "_CustomScriptMessage", "_MessagePopup"})
        if (auto added = scheduler.register_binding(sink, [](auth::BindingContext&, const auth::ValueList&) {
                return Values::success({}); }); !added) return added;
    auto sinks = auth::script_error_sinks();
    if (auto added = scheduler.register_binding("_ScriptMessage", std::move(sinks.script_message)); !added) return added;
    return scheduler.register_binding("DumpCallStack", std::move(sinks.dump_call_stack));
}

// #6819: Player.Is_Ally / Is_Enemy / Make_Ally / Make_Enemy on the galactic hosts, with the battle host's results. A read
// asks the step's batch first (a Make_* of the same step shows), else the completed world through `reader`.
static core::Result<void> register_player_stances(auth::ScriptScheduler& scheduler, const auth::GalacticSnapshotReader& reader) {
    using Values = core::Result<auth::ValueList>;
    const auto player_at = [](const auth::ValueList& args, std::size_t index) -> const auth::Handle* {
        const auto* handle = args.size() > index ? std::get_if<auth::Handle>(&args[index].data) : nullptr;
        return handle && handle->kind == script::foc::handle_player ? handle : nullptr;
    };
    for (const bool enemy : {false, true}) {
        const std::string name = enemy ? "Is_Enemy" : "Is_Ally";
        if (auto added = scheduler.register_method(script::foc::handle_player, name,
                [reader, player_at, enemy, name](auth::BindingContext& context, const auth::ValueList& args) -> Values {
            const auto* self = player_at(args, 0);
            const auto* other = args.size() == 2 ? player_at(args, 1) : nullptr;
            if (!self || !other) {
                // The original reports the bad call and answers false.
                context.report(auth::codes::script_error, name + " expects one player");
                return Values::success({auth::Value{false}});
            }
            auto answer = context.query_immediate("galactic.player_stance", {args[0], args[1]});
            if (answer) {
                const auto* value = answer.value().size() == 2 ? std::get_if<bool>(&answer.value()[enemy ? 1 : 0].data) : nullptr;
                return value ? Values::success({auth::Value{*value}}) : Values::failure(problem(name + ": stance result is invalid"));
            }
            if (answer.error().code != auth::codes::missing_api) return answer;
            const auto snapshot = reader ? reader() : nullptr;
            const auto read = snapshot ? read_player_stance(*snapshot, static_cast<gc::PlayerId>(self->id),
                static_cast<gc::PlayerId>(other->id)) : std::nullopt;
            if (!read) return Values::failure(problem(name + " requires two players of the galaxy"));
            return Values::success({auth::Value{enemy ? read->enemy : read->allied}});
        }); !added) return added;
    }
    for (const bool ally : {true, false}) {
        const std::string name = ally ? "Make_Ally" : "Make_Enemy";
        if (auto added = scheduler.register_method(script::foc::handle_player, name,
                [player_at, ally, name](auth::BindingContext& context, const auth::ValueList& args) -> Values {
            if (args.size() != 2 || !player_at(args, 0) || !player_at(args, 1))
                return Values::failure(problem("Player." + name + " expects one player"));
            auto result = context.apply_immediate("galactic.set_stance", {args[0], args[1], auth::Value{ally}});
            if (!result) return result;
            return Values::success({});
        }); !added) return added;
    }
    return core::Result<void>::success();
}

// GOL-21: object.Attach_Particle_Effect(type or type name[, bone name]) on the galactic hosts, with the original's argument
// rules: a bad call is reported and answers nothing. The original creates a particle object on the receiver and answers its
// wrapper; we create none and answer nothing. On the story host (`draws`) a good call is published for the galaxy map to
// draw; the object host's presentation is not published, so there a good call is reported.
// WGUI-115: Game_Message(key) queues urgent advisor text on the machine running the script; it names no player, so in a
// lockstep game every player's HUD shows it. Presentation only.
static core::Result<void> register_game_message(auth::ScriptScheduler& scheduler) {
    return scheduler.register_binding("Game_Message",
            [](auth::BindingContext& context, const auth::ValueList& args) -> core::Result<auth::ValueList> {
        const auto* key = args.size() == 1 ? std::get_if<std::string>(&args[0].data) : nullptr;
        if (!key) return core::Result<auth::ValueList>::failure(problem("Game_Message requires exactly one text key"));
        context.issue_presentation(std::string(verb_game_message), {auth::Value::text(*key)});
        return core::Result<auth::ValueList>::success({});
    });
}

static core::Result<void> register_particle_attach(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players,
    const bool draws) {
    using Values = core::Result<auth::ValueList>;
    std::set<std::string> types;
    std::map<std::uint64_t, std::string> names;
    for (const auto* table : {&players.types, &players.unplaced_types})
        for (const auto& [name, id] : *table) {
            types.insert(upper_text(name));
            names.emplace(id, upper_text(name));
        }
    return scheduler.register_method(script::foc::handle_game_object, "Attach_Particle_Effect",
            [types = std::move(types), names = std::move(names), draws](auth::BindingContext& context,
                const auth::ValueList& args) -> Values {
        const auto refuse = [&](const std::string& what) {
            context.report(auth::codes::script_error, "Attach_Particle_Effect: " + what);
            return Values::success({});
        };
        if (args.size() != 2 && args.size() != 3) return refuse("expected 1 or 2 parameters");
        const auto* name = std::get_if<std::string>(&args[1].data);
        const auto* type = std::get_if<auth::Handle>(&args[1].data);
        if (!name && !(type && type->kind == script::foc::handle_type)) return refuse("parameter 1 is not a type or a type name");
        if (name && !types.contains(upper_text(*name))) return refuse("unknown game object type " + *name);
        if (args.size() == 3 && !std::get_if<std::string>(&args[2].data)) return refuse("parameter 2 is not a bone name");
        if (!draws) {
            context.report(auth::codes::unsupported_api,
                "Attach_Particle_Effect: an object script's particle is not drawn on the galaxy map; the script continues");
            return Values::success({});
        }
        const auto* receiver = std::get_if<auth::Handle>(&args[0].data);
        std::string particle = name ? upper_text(*name) : std::string{};
        if (type)
            if (const auto found = names.find(type->id); found != names.end()) particle = found->second;
        if (receiver && !particle.empty())
            context.issue_presentation(std::string(verb_particle_attach),
                {auth::Value::text(std::to_string(receiver->id)), auth::Value::text(particle)});
        return Values::success({});
    });
}

core::Result<void> register_galactic_object_bindings(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players,
    const std::shared_ptr<GalacticStoryLink>& story_link, auth::GlobalValueReader globals) {
    using Values = core::Result<auth::ValueList>;
    if (auto added = auth::register_shared_global_values(scheduler, std::move(globals)); !added) return added;
    // GOL-17: the mounted equations, answered by the world host's perception query.
    if (auto added = scheduler.register_binding("EvaluatePerception", [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        auto result = context.query_immediate("galactic.perception", args);
        if (result || result.error().code != auth::codes::missing_api) return result;
        auto error = problem("EvaluatePerception is not available for galactic object scripts: this host has no perception equations");
        error.code = std::string(auth::codes::missing_api);
        return Values::failure(std::move(error));
    }); !added) return added;
    if (auto added = auth::register_string_compare(scheduler); !added) return added;
    if (auto added = register_weighted_lists(scheduler); !added) return added;
    // Find_Player: the story host's lookup. "local" is the shared co-op player where one exists, else the solo reference human.
    if (auto added = scheduler.register_binding("Find_Player", make_player_lookup(players, players.multiplayer)); !added)
        return added;
    std::map<std::string, sim::galactic::TypeId> names;
    std::map<std::string, sim::galactic::PlanetId> planet_names;
    for (const auto& [name, id] : players.planets) {
        const auto [at, inserted] = planet_names.try_emplace(upper_text(name), id);
        if (!inserted && id < at->second) at->second = id;
    }
    std::map<sim::galactic::TypeId, std::string> type_names;
    for (const auto& [name, id] : players.types) {
        const auto [at, inserted] = names.try_emplace(lower(name), id);
        if (!inserted && id < at->second) at->second = id;
        type_names.try_emplace(id, name);
    }
    // Retail resolves any defined type by name, also one nothing has built yet; such a type simply has no objects.
    for (const auto& [name, id] : players.unplaced_types) {
        names.try_emplace(lower(name), id);
        type_names.try_emplace(id, name);
    }
    if (auto added = scheduler.register_binding("Get_Game_Mode", [](auth::BindingContext&, const auth::ValueList&) {
        return Values::success({auth::Value::text("Galactic")});
    }); !added) return added;
    // L-51: galactic mode is always a campaign game.
    if (auto added = scheduler.register_binding("Is_Campaign_Game", [](auth::BindingContext&, const auth::ValueList&) {
        return Values::success({auth::Value{true}});
    }); !added) return added;
    // T6: the story host's FindPlanet (the newest planet of a repeated name, RGC-113) and random calls (RGC-195..198).
    std::map<std::string, sim::galactic::PlanetId> found_planets;
    for (const auto& [name, id] : players.planets) {
        const auto [at, inserted] = found_planets.try_emplace(lower(name), id);
        if (!inserted && id > at->second) at->second = id;
    }
    if (auto added = scheduler.register_binding("FindPlanet", [found_planets = std::move(found_planets)](
            auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* name = args.empty() ? nullptr : std::get_if<std::string>(&args[0].data);
        if (!name) {
            context.report(auth::codes::invalid_request, "FindPlanet requires a string first argument");
            context.request_exit();
            return Values::success({});
        }
        const auto found = found_planets.find(lower(*name));
        if (found == found_planets.end()) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, found->second}}});
    }); !added) return added;
    // The list's Lua half is a prelude from the manifest, which GalacticObjectScripts::create_scheduler pins (like the
    // weighted list above); a scheduler built without object modules gets neither.
    const bool random_calls = scheduler.has_module(story_random::distribution_module);
    if (random_calls)
        if (auto added = story_random::register_story_random(scheduler, players.multiplayer); !added) return added;
    // TL-12 / #7132: Lock_Tech and Unlock_Tech, applied by the reward provider in the ordered commit of the report.
    std::map<std::uint64_t, bool> tech_players;
    for (const auto& player : players.players) tech_players.emplace(player.id, true);
    std::map<sim::galactic::TypeId, std::string> tech_types;
    for (const auto& [name, id] : players.types) tech_types.try_emplace(id, name);
    for (const auto& [name, id] : players.unplaced_types) tech_types.try_emplace(id, name);
    for (const auto& [method, reward] : {std::pair<std::string_view, std::string_view>{"Lock_Tech", "LOCK_TECH"},
             {"Unlock_Tech", "UNLOCK_TECH"}}) {
        if (auto added = scheduler.register_method(script::foc::handle_player, std::string(method),
                [method = std::string(method), reward = std::string(reward), tech_players, tech_types](
                    auth::BindingContext& context, const auth::ValueList& args) -> Values {
            const auto* type = args.size() == 2 ? std::get_if<auth::Handle>(&args[1].data) : nullptr;
            const auto* self = args.empty() ? nullptr : std::get_if<auth::Handle>(&args[0].data);
            if (!self || self->kind != script::foc::handle_player || !tech_players.contains(self->id))
                return Values::failure(problem(method + " requires a registered player"));
            if (!type || type->kind != script::foc::handle_type || !tech_types.contains(type->id)) {
                // WST-126a: a wrong count or a value that is no object type is reported and ends the script; this thread runs on.
                context.report(auth::codes::invalid_request, method + " requires a registered object type");
                context.request_exit();
                return Values::success({});
            }
            if (auto kept = keep_technology_entry(context, reward, self->id, tech_types.at(type->id), {}); !kept) return kept;
            context.issue_command(std::string(verb_story_effect), {auth::Value::text(reward),
                auth::Value::text(std::to_string(self->id)), auth::Value::text(tech_types.at(type->id)), auth::Value::text({})});
            return Values::success({});
        }); !added) return added;
    }
    // GA-10: the player wrapper answers the upper-case faction identifier in object scripts too.
    std::map<std::uint64_t, std::string> object_factions;
    for (const auto& player : players.players) object_factions.emplace(player.id, upper_text(player.faction));
    if (auto added = scheduler.register_method(script::foc::handle_player, "Get_Faction_Name",
            [object_factions = std::move(object_factions)](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* player = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto found = player && player->kind == script::foc::handle_player ? object_factions.find(player->id) : object_factions.end();
        if (found == object_factions.end()) return Values::failure(problem("Get_Faction_Name requires a registered player"));
        return Values::success({auth::Value::text(found->second)});
    }); !added) return added;
    std::map<std::uint64_t, bool> object_neutral;
    std::map<std::uint64_t, std::string> object_difficulty;
    for (const auto& player : players.players) {
        object_neutral.emplace(player.id, player.neutral);
        const auto level = lower(player.difficulty);
        object_difficulty.emplace(player.id, level == "easy" ? "Easy" : level == "normal" ? "Normal" : level == "hard" ? "Hard" : player.difficulty);
    }
    if (auto added = scheduler.register_method(script::foc::handle_player, "Is_Neutral",
            [object_neutral = std::move(object_neutral)](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* player = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto found = player && player->kind == script::foc::handle_player ? object_neutral.find(player->id) : object_neutral.end();
        if (found == object_neutral.end()) return Values::failure(problem("Is_Neutral requires a registered player"));
        return Values::success({auth::Value{found->second}});
    }); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_player, "Get_Difficulty",
            [object_difficulty = std::move(object_difficulty)](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* player = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto found = player && player->kind == script::foc::handle_player ? object_difficulty.find(player->id) : object_difficulty.end();
        if (found == object_difficulty.end()) return Values::failure(problem("Get_Difficulty requires a registered player"));
        return Values::success({auth::Value::text(found->second)});
    }); !added) return added;
    // #7964: the planet-upgrade structure scripts ask the owner's seat before they message it.
    if (auto added = register_player_is_human(scheduler, players, {}); !added) return added;
    if (auto added = register_player_name(scheduler, players); !added) return added;
    if (auto added = register_player_stances(scheduler, {}); !added) return added;
    if (auto added = register_type_reach(scheduler, players); !added) return added;
    if (auto added = register_particle_attach(scheduler, players, false); !added) return added;
    if (auto added = register_type_tech_level(scheduler, players); !added) return added;
    if (auto added = register_game_message(scheduler); !added) return added;
    // Find_First_Object: the story host's rule (register_galactic_first_object) over the world query: a planet of that name, or a
    // live object of the type of that name. Both are candidates; the newest (highest identity) wins (RGC-113).
    if (auto added = scheduler.register_binding("Find_First_Object", [names, planet_names = std::move(planet_names)](
            auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* name = args.empty() ? nullptr : std::get_if<std::string>(&args[0].data);
        if (!name) return Values::failure(problem("Find_First_Object requires a string first argument"));
        const auto key = upper_text(*name);
        std::optional<std::uint64_t> selected;
        const auto consider = [&](std::uint64_t id) { if (id && (!selected || id > *selected)) selected = id; };
        if (const auto planet = planet_names.find(key); planet != planet_names.end()) {
            auto valid = context.query_immediate("galactic.object_valid",
                {auth::Value{auth::Handle{script::foc::handle_game_object, planet->second}}});
            if (!valid) return valid;
            const auto* alive = valid.value().empty() ? nullptr : std::get_if<bool>(&valid.value().front().data);
            if (alive && *alive) consider(planet->second);
        }
        if (const auto type = names.find(lower(*name)); type != names.end()) {
            auto found = context.query_immediate("galactic.object_find_all",
                {auth::Value{auth::Handle{script::foc::handle_type, type->second}}});
            if (!found) return found;
            const auto* rows = found.value().empty() ? nullptr : std::get_if<auth::ValueList>(&found.value().front().data);
            if (rows) for (const auto& row : *rows)
                if (const auto* handle = std::get_if<auth::Handle>(&row.data)) consider(handle->id);
        }
        if (!selected) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, *selected}}});
    }); !added) return added;
    if (auto added = scheduler.register_binding("Find_Object_Type", [names = std::move(names)](
            auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* name = args.empty() ? nullptr : std::get_if<std::string>(&args[0].data);
        if (!name) return Values::failure(problem("Find_Object_Type requires a type name"));
        const auto found = names.find(lower(*name));
        if (found == names.end()) return Values::success({});
        return Values::success({auth::Value{auth::Handle{script::foc::handle_type, found->second}}});
    }); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_type, "Get_Name", [type_names = std::move(type_names)](
            auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* type = args.empty() ? nullptr : std::get_if<auth::Handle>(&args[0].data);
        if (!type || type->kind != script::foc::handle_type) return Values::failure(problem("Get_Name requires a type"));
        const auto found = type_names.find(type->id);
        return found == type_names.end() ? Values::success({}) : Values::success({auth::Value::text(found->second)});
    }); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_type, "Is_Valid", [types = players.types, unplaced = players.unplaced_types](
            auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* type = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        const auto has = [&](const auto& rows) {
            return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.second == type->id; });
        };
        const bool found = type && type->kind == script::foc::handle_type && (has(types) || has(unplaced));
        return Values::success({auth::Value{found}});
    }); !added) return added;
    if (auto added = register_type_build_cost(scheduler, players); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_player, "Give_Money",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        auto result = context.apply_immediate("galactic.give_money", args);
        if (!result) return result;
        return Values::success({});
    }); !added) return added;
    if (auto added = scheduler.register_binding("Find_All_Objects_Of_Type", [](auth::BindingContext& context,
            const auth::ValueList& args) -> Values {
        auto result = context.query_immediate("galactic.object_find_all", args);
        if (!result && result.error().code == object_filter_error)
            return script_error_exit(context, result.error().message); // RS-01, L-61
        return result;
    }); !added) return added;
    // `TestValid` is the data's own Lua function (the stock base library defines it over the wrapper's `Is_Valid`
    // method), so it is no native binding: a protected native of that name would make every such library fail to load.
    if (auto added = register_player_valid(scheduler, players); !added) return added;
    if (auto added = scheduler.register_binding("Spawn_Unit", [](auth::BindingContext& context,
            const auth::ValueList& args) -> Values {
        if (args.size() < 3) return Values::failure(problem("Spawn_Unit requires type, planet and player"));
        const auto* type = std::get_if<auth::Handle>(&args[0].data);
        const auto* planet = std::get_if<auth::Handle>(&args[1].data);
        const auto* player = std::get_if<auth::Handle>(&args[2].data);
        if (!type || type->kind != script::foc::handle_type || !planet || planet->kind != script::foc::handle_game_object
            || !player || player->kind != script::foc::handle_player)
            return Values::failure(problem("Spawn_Unit requires type, planet and player handles"));
        auto result = context.apply_immediate("galactic.spawn_unit", {args[2], args[1], args[0]});
        if (result && result.value().empty()) context.report(auth::codes::script_warning, "Spawn_Unit: the type created no object");
        return result;
    }); !added) return added;
    for (const auto& [method, query] : std::array<std::pair<std::string_view, std::string_view>, 5>{{
             {"Is_Valid", "galactic.object_valid"}, {"Get_Type", "galactic.object_type"},
             {"Get_Game_Scoring_Type", "galactic.object_type"},
             {"Get_Owner", "galactic.object_owner"}, {"Get_Planet_Location", "galactic.object_planet"}}}) {
        if (auto added = scheduler.register_method(script::foc::handle_game_object, method,
                [query = std::string(query)](auth::BindingContext& context, const auth::ValueList& args) {
                    return context.query_immediate(query, args);
                }); !added) return added;
    }
    // GOL-23: arguments after the object are ignored; an object that is gone answers nothing, without an error.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Can_Move",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (args.empty()) return Values::failure(problem("Can_Move requires an object"));
        return context.query_immediate("galactic.object_can_move", {args.front()});
    }, auth::ScriptScheduler::MethodArguments::object_only); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Prevent_AI_Usage",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        auto result = context.apply_immediate("galactic.story_prevent_ai_usage", args);
        if (!result) return result;
        const auto* applied = result.value().empty() ? nullptr : std::get_if<bool>(&result.value()[0].data);
        if (!applied) return Values::failure(problem("Prevent_AI_Usage native result is invalid"));
        if (!*applied) context.report(auth::codes::script_warning, prevent_ai_usage_warning(result.value()));
        return Values::success({});
    }); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Despawn",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (args.size() != 1) return Values::failure(problem("Despawn requires an object"));
        auto result = context.apply_immediate("galactic.object_despawn", args);
        if (!result) return result;
        return Values::success({});
    }); !added) return added;
    if (auto added = register_service_wrapper(scheduler); !added) return added;
    if (auto added = register_debug_sinks(scheduler); !added) return added;
    if (auto added = scheduler.register_binding("Script.Debug_Should_Issue_Event_Alert",
            [](auth::BindingContext&, const auth::ValueList&) { return Values::success({auth::Value{false}}); }); !added) return added;
    std::vector<std::string_view> implemented{"Get_Game_Mode", "Is_Campaign_Game", "Find_Object_Type", "Find_All_Objects_Of_Type", "Find_Player", "Find_First_Object",
        "WeightedTypeList.Create", "Spawn_Unit", "EvaluatePerception", "Game_Message", "FindPlanet",
        "_OuputDebug", "_ScriptMessage", "_CustomScriptMessage", "_MessagePopup", "DumpCallStack",
        "Script.Debug_Should_Issue_Event_Alert"};
    if (random_calls)
        implemented.insert(implemented.end(), {"GameRandom", "GameRandom.Get_Float", "GameRandom.Free_Random", "DiscreteDistribution.Create"});
    if (story_link) {
        std::vector<core::Diagnostic> errors;
        script::foc::detail::register_story_plot_bindings(scheduler,
            script::foc::StoryPlotAccess([story_link] { return story_link->impl().plots.link.get(); }), errors, story_token_names(players));
        if (!errors.empty()) return core::Result<void>::failure(errors.front());
        implemented.push_back("Get_Story_Plot");
        std::map<std::uint64_t, std::string> planets;
        for (const auto& [name, id] : players.planets) planets.try_emplace(id, upper_text(name));
        if (auto added = scheduler.register_binding("Story_Event", [planets = std::move(planets)](
                auth::BindingContext& context, const auth::ValueList& args) -> Values {
            if (args.empty() || args.size() > 2 || !std::holds_alternative<std::string>(args[0].data))
                return Values::failure(problem("Story_Event expects a name and an optional object"));
            std::string planet;
            bool has_object = false;
            if (args.size() == 2 && !std::holds_alternative<std::monostate>(args[1].data)) {
                const auto* object = std::get_if<auth::Handle>(&args[1].data);
                if (!object || object->kind != script::foc::handle_game_object)
                    return Values::failure(problem("Story_Event: the second argument must be a game object"));
                has_object = true;
                if (const auto found = planets.find(object->id); found != planets.end()) planet = found->second;
            }
            context.issue_command(std::string(verb_story_event), {auth::Value::text(std::get<std::string>(args[0].data)),
                auth::Value::text(has_object ? "1" : "0"), auth::Value::text(planet)});
            return Values::success({});
        }); !added) return added;
        implemented.push_back("Story_Event");
        if (auto added = scheduler.register_binding("Check_Story_Flag", [story_link](
                auth::BindingContext& context, const auth::ValueList& args) -> Values {
            if (args.size() < 2 || args.size() > 4 || !std::holds_alternative<std::string>(args[1].data))
                return Values::failure(problem("Check_Story_Flag expects a player, a flag name, an optional planet and an optional reset"));
            const auto* player = std::get_if<auth::Handle>(&args[0].data);
            if (!player && !std::holds_alternative<std::monostate>(args[0].data))
                return Values::failure(problem("Check_Story_Flag: the first argument must be a player"));
            std::uint64_t planet{};
            if (args.size() > 2 && !std::holds_alternative<std::monostate>(args[2].data)) {
                const auto* object = std::get_if<auth::Handle>(&args[2].data);
                if (!object || object->kind != script::foc::handle_game_object)
                    return Values::failure(problem("Check_Story_Flag: the planet must be a game object or nil"));
                planet = object->id;
            }
            bool reset = false;
            if (args.size() > 3 && !std::holds_alternative<std::monostate>(args[3].data)) {
                const auto* value = std::get_if<bool>(&args[3].data);
                if (!value) return Values::failure(problem("Check_Story_Flag: reset must be a Boolean or nil"));
                reset = *value;
            }
            if (!player || player->kind != script::foc::handle_player) return Values::success({auth::Value{false}});
            const auto& name = std::get<std::string>(args[1].data);
            const auto* sink = story_link->impl().sink.get();
            const bool set = sink && sink->flag(static_cast<story::Player>(player->id), planet, name);
            if (set && reset)
                context.issue_command(std::string(verb_story_flag_clear), {auth::Value::text(std::to_string(player->id)),
                    auth::Value::text(std::to_string(planet)), auth::Value::text(name)});
            return Values::success({auth::Value{set}});
        }); !added) return added;
        implemented.push_back("Check_Story_Flag");
    }
    for (const std::string_view name : auth::missing_galactic_api_names()) {
        const std::string_view receiver = name.substr(0, name.find('.'));
        if (receiver != name && (receiver == "Object" || receiver == "Target" || receiver == "Budget"
            || receiver == "FreeStore" || receiver == "PlayerObject")) implemented.push_back(name);
    }
    return auth::register_missing_galactic_api(scheduler, implemented);
}

namespace {
class GalacticObjectEngine final : public auth::GalacticObjectScriptEngine {
public:
    GalacticObjectEngine(std::shared_ptr<const GalacticObjectScripts> content, GalacticObjectEffectsFactory effects,
        std::size_t max_instances) : content_(std::move(content)), effects_(std::move(effects)), max_instances_(max_instances) {}
    core::Result<auth::ServiceReport> service(const sim::PartitionExecutor& executor,
        sim::galactic::GalacticSession& world, auth::ScriptScheduler& scheduler) override {
        // The effect owner is scoped to this completed-world visit. Install it
        // before admission because a module's initial chunk may use bindings.
        if (effects_) {
            auto host = effects_(world, executor);
            if (!host) return core::Result<auth::ServiceReport>::failure(host.error());
            if (auto bound = scheduler.set_immediate_effect_host(std::move(host).value(), max_instances_); !bound)
                return core::Result<auth::ServiceReport>::failure(bound.error());
        }
        const auto snapshot = world.snapshot();
        if (!snapshot) return core::Result<auth::ServiceReport>::failure(problem("object scripts require a world snapshot"));
        // The scheduler keeps an attachment whose instance, object, generation and module equal a desired one, and adds only
        // desired attachments it does not hold. When the desired list is exactly the attachments the scheduler holds, its
        // reconcile therefore removes nothing, creates nothing and reports nothing: skip it. The list is rebuilt every tick.
        std::vector<auth::ScriptDiagnostic> diagnostics;
        {
            gc_profile::Scope reconcile_scope(gc_profile::Phase::obj_reconcile);
            auto desired = content_->attachments(snapshot->actor_records(), executor);
            if (!desired) return core::Result<auth::ServiceReport>::failure(desired.error());
            auto& wanted = desired.value();
            std::sort(wanted.begin(), wanted.end(), [](const auto& a, const auto& b) { return a.instance < b.instance; });
            const auto held = scheduler.object_scripts(); // ascending by instance
            const bool unchanged = std::equal(wanted.begin(), wanted.end(), held.begin(), held.end(), [](const auto& a, const auto& b) {
                return a.instance == b.instance && a.object == b.object && a.generation == b.generation && a.module == b.module;
            });
            if (!unchanged) {
                auto attached = scheduler.reconcile_objects(std::move(wanted));
                if (!attached) return core::Result<auth::ServiceReport>::failure(attached.error());
                diagnostics = std::move(attached).value();
            }
        }
        auto result = content_->service(scheduler, world.clock().galactic_frame, executor);
        if (!result) return result;
        result.value().diagnostics.insert(result.value().diagnostics.begin(),
            std::make_move_iterator(diagnostics.begin()), std::make_move_iterator(diagnostics.end()));
        content_->describe_diagnostics(result.value().diagnostics, snapshot->actor_records());
        return result;
    }
private:
    std::shared_ptr<const GalacticObjectScripts> content_;
    GalacticObjectEffectsFactory effects_;
    std::size_t max_instances_{};
};
}

std::shared_ptr<auth::GalacticObjectScriptEngine> make_galactic_object_engine(
    std::shared_ptr<const GalacticObjectScripts> content, GalacticObjectEffectsFactory effects, std::size_t max_instances) {
    return content && max_instances ? std::make_shared<GalacticObjectEngine>(std::move(content), std::move(effects), max_instances) : nullptr;
}

core::Result<void> configure_world_object_scripts(GameSession& game, std::shared_ptr<const GalacticObjectScripts> content,
    const std::shared_ptr<GalacticStoryLink>& link, GalacticObjectEffectsFactory effects, std::size_t max_instances) {
    if (!content || !link || !effects || !game.galactic_scripts() || !game.galactic_scripts()->object_scheduler())
        return core::Result<void>::failure(problem("world object scripts require content, story link, effect owner and scheduler"));
    auto engine = make_galactic_object_engine(std::move(content), std::move(effects), max_instances);
    if (!engine) return core::Result<void>::failure(problem("world object script engine has invalid limits"));
    if (auto installed = game.galactic_scripts()->set_object_engine(std::move(engine)); !installed) return installed;
    return game.connect_story_link(link);
}

core::Result<void> install_world_object_scripts(GameSession& game, std::shared_ptr<const GalacticObjectScripts> content,
    auth::SessionConfig config, const GalacticStoryPlayers& players, const std::shared_ptr<GalacticStoryLink>& link,
    GalacticObjectEffectsFactory effects, std::size_t max_instances) {
    if (!content || !link || !effects || !max_instances)
        return core::Result<void>::failure(problem("world object scripts require prepared content and services"));
    if (content->types().empty()) return core::Result<void>::success();
    auto objects = content->create_scheduler(config);
    if (!objects) return core::Result<void>::failure(objects.error());
    if (auto bound = register_galactic_object_bindings(objects.value(), players, link); !bound) return bound;
    if (auto* scripts = game.galactic_scripts()) {
        if (auto installed = scripts->set_object_scheduler(std::move(objects).value()); !installed) return installed;
    } else {
        auto ai = auth::ScriptScheduler::create(config, {});
        if (!ai) return core::Result<void>::failure(ai.error());
        auto story = auth::ScriptScheduler::create(config, {});
        if (!story) return core::Result<void>::failure(story.error());
        if (auto installed = game.install_galactic_scripts(std::move(ai).value(), std::move(story).value(), {},
                std::move(objects).value()); !installed) return installed;
    }
    return configure_world_object_scripts(game, std::move(content), link, std::move(effects), max_instances);
}

// The one scheduler builder: the public one searches Library and Story, the scoring-definitions run also Miscellaneous (the
// authored scoring module requires its siblings there). Same API set, same bindings.
static core::Result<auth::ScriptScheduler> build_story_scheduler(const GalacticStoryScripts& content, auth::SessionConfig base,
    bool multiplayer, const GalacticStoryPlayers& players, auth::GalacticSnapshotReader reader, auth::GlobalValueReader globals,
    const std::shared_ptr<GalacticStoryLink>& link_in, std::vector<std::string> directories,
    std::shared_ptr<std::map<std::string, auth::Value>> deferred_seed = {});

core::Result<void> GalacticStoryScripts::pin_scoring_module(const vfs::Vfs& files, GalacticStoryScripts& into) {
    using Void = core::Result<void>;
    // WGP-111: the module is the one the authored constants name, in the effective layering.
    const auto constants = data::load_document(files, "data/xml/gameconstants.xml");
    if (!constants) return Void::success();
    std::string module;
    for (const auto& child : constants.value().root.children) {
        if (child.name != "Game_Scoring_Script_Name") continue;
        data::tag_trace::used(child);
        module = core::trim(child.raw_text);
    }
    if (module.empty()) return Void::success();
    if (module.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) {
        into.notes_.push_back("scoring definitions: Game_Scoring_Script_Name " + module + " is not a module name; its definitions did not run");
        return Void::success();
    }
    const std::string path = std::string(miscellaneous_prefix) + lower(module) + ".lua";
    auto assets = files.enumerate("data/scripts", ".lua");
    if (!assets) return Void::failure(assets.error());
    // The scoring module and every sibling it may require; Library and Story are pinned already.
    bool authored = false;
    script::ScriptModules siblings;
    for (const auto& asset : assets.value()) {
        if (!asset.canonical_path.starts_with(miscellaneous_prefix) || siblings.contains(asset.canonical_path)) continue;
        authored |= asset.canonical_path == path;
        auto script = script::read_script(files, asset.canonical_path);
        if (!script) return Void::failure(script.error());
        siblings.emplace(asset.canonical_path, std::move(script).value());
    }
    if (!authored) return Void::success(); // named module is not authored: nothing to run, as at the campaign end
    into.scoring_module_ = path;
    into.scoring_modules_ = std::move(siblings);
    return Void::success();
}

void GalacticStoryScripts::evaluate_scoring_definitions(const auth::SessionConfig& base, bool multiplayer, const GalacticStoryPlayers& players,
    auth::GalacticSnapshotReader reader) const {
    initial_globals_.clear();
    scoring_notes_.clear();
    if (scoring_module_.empty()) return;
    GalacticStoryScripts sandbox;
    sandbox.modules_ = modules_;
    for (const auto& [path, text] : scoring_modules_) sandbox.modules_.emplace(path, text);
    Entry entry;
    entry.subplot = "scoring definitions";
    entry.script = scoring_module_;
    entry.module = scoring_module_;
    entry.instance = first_story_script_instance;
    sandbox.entries_.push_back(entry);
    auto scheduler = build_story_scheduler(sandbox, base, multiplayer, players, std::move(reader), {}, {},
        {std::string(library_prefix_directory), std::string(story_directory), std::string(miscellaneous_directory)});
    if (!scheduler) { scoring_notes_.push_back("scoring definitions: " + scoring_module_ + " did not run: " + scheduler.error().message); return; }
    if (auto created = scheduler.value().create_instance(entry.instance, entry.module); !created) {
        scoring_notes_.push_back("scoring definitions: " + scoring_module_ + " did not start: " + created.error().code + " " + created.error().message);
        return;
    }
    auth::ScriptEvent event;
    event.key = {scheduler.value().completed_tick() + 1, auth::first_simulation_producer, entry.instance, 0};
    event.target = entry.instance;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Base_Definitions";
    if (auto posted = scheduler.value().submit_event(std::move(event)); !posted) {
        scoring_notes_.push_back("scoring definitions: " + scoring_module_ + " did not run: " + posted.error().message);
        return;
    }
    // #8532: the game starts the scoring script's Galactic mode at campaign start; its handler publishes values (the map
    // name) the story scripts read before any plot runs. It follows the definitions in the same service.
    if (!players.campaign_name.empty()) {
        auth::ScriptEvent mode;
        mode.key = {scheduler.value().completed_tick() + 1, auth::first_simulation_producer, entry.instance, 1};
        mode.target = entry.instance;
        mode.kind = auth::ScriptEvent::Kind::call;
        mode.name = "Game_Mode_Starting_Event";
        // The engine names the campaign in upper case (debug build log: "Mode Galactic (SANDBOX_EQUAL_FOOTING_EMPIRE)" for the authored
        // Sandbox_Equal_Footing_Empire); mod scripts key their tables on that spelling.
        mode.arguments = {auth::Value::text("Galactic"), auth::Value::text(upper_text(players.campaign_name))};
        if (auto posted = scheduler.value().submit_event(std::move(mode)); !posted) {
            scoring_notes_.push_back("scoring definitions: " + scoring_module_ + " mode start did not run: " + posted.error().message);
            return;
        }
    }
    auth::ServiceOptions options;
    options.time_tick = 1;
    options.host_paced = [](std::uint64_t) { return true; };
    const sim::InlineExecutor executor;
    auto report = scheduler.value().service(executor, options);
    if (!report) { scoring_notes_.push_back("scoring definitions: " + scoring_module_ + " did not run: " + report.error().message); return; }
    for (const auto& row : report.value().diagnostics)
        if (row.code != auth::codes::script_log) scoring_notes_.push_back("scoring definitions: " + scoring_module_ + ": " + row.code + " " + row.message);
    for (const auto& command : report.value().commands) {
        if (command.verb != auth::global_value_command || command.arguments.size() != 2) continue;
        const auto* name = std::get_if<std::string>(&command.arguments[0].data);
        if (name == nullptr || std::holds_alternative<std::monostate>(command.arguments[1].data)) continue; // a nil write starts nothing
        initial_globals_.insert_or_assign(*name, command.arguments[1]);
    }
}

core::Result<std::shared_ptr<const GalacticStoryScripts>> GalacticStoryScripts::load(
    const vfs::Vfs& files, std::span<const story::SubPlotDef> subplots) {
    using Result = core::Result<std::shared_ptr<const GalacticStoryScripts>>;
    auto out = std::make_shared<GalacticStoryScripts>();
    // #9324: the scoring module is named by the game constants, independent of the plots: a campaign with a scoring script and no
    // plot Lua still runs it (its definitions, its Galactic mode start, the auto-resolve reset).
    if (auto pinned = pin_scoring_module(files, *out); !pinned) return Result::failure(pinned.error());
    // Nothing to pin when no sub-plot names a script and no scoring module is authored: the story scheduler stays empty, as before.
    if (out->scoring_module_.empty() && std::none_of(subplots.begin(), subplots.end(), [](const auto& sub) { return !sub.script.empty(); }))
        return Result::success(std::move(out));
    auto assets = files.enumerate("data/scripts", ".lua");
    if (!assets) return Result::failure(assets.error());
    for (const auto& asset : assets.value()) {
        const auto& path = asset.canonical_path;
        if (!path.starts_with(library_prefix) && !path.starts_with(story_prefix)) continue;
        if (out->modules_.contains(path)) continue;
        auto script = script::read_script(files, path);
        if (!script) return Result::failure(script.error());
        out->modules_.emplace(path, std::move(script).value());
    }
    admit_parent_requires(files, out->modules_, std::array<std::string_view, 2>{library_prefix_directory, story_directory});
    const auto names_symbol = [](const std::string_view text, std::string_view symbol) {
        const auto word = [](char c) { return core::ascii_alnum(static_cast<unsigned char>(c)) || c == '_'; };
        for (auto at = text.find(symbol); at != std::string_view::npos; at = text.find(symbol, at + 1)) {
            const auto end = at + symbol.size();
            if ((at == 0 || !word(text[at - 1])) && (end >= text.size() || !word(text[end]))) return true;
        }
        return false;
    };
    const auto find = [&](bool& uses, const std::string_view text, const std::initializer_list<std::string_view> symbols) {
        for (const auto symbol : symbols) uses = uses || names_symbol(text, symbol);
    };
    for (const auto& [path, bytes] : out->modules_) {
        const script::SearchableScript module(bytes);
        find(out->uses_immediate_effects_, module.text(), {"Spawn_Unit", "Prevent_AI_Usage", "Give_Money", "Assemble_Fleet", "Make_Ally", "Make_Enemy", "Change_Owner",
            "Set_Check_Contested_Space", "Set_Tech_Level", "Lock_Tech", "Unlock_Tech"});
        find(out->uses_perception_, module.text(), {"EvaluatePerception", "Reachable_Target", "Find_Path"}); // GA-13, WST-133, GA-02
        find(out->uses_object_query_, module.text(), {"Find_All_Objects_Of_Type", "Is_Category", "Has_Property", "Is_Hero"}); // GOL-11
        find(out->uses_tray_, module.text(), {auth::tray_table});
        find(out->uses_tray_click_, module.text(), {auth::tray_click_callback});
        find(out->uses_tray_refresh_, module.text(), {auth::tray_refresh_callback});
    }
    for (const auto& [path, bytes] : out->scoring_modules_) {
        const script::SearchableScript module(bytes);
        find(out->uses_immediate_effects_, module.text(), {"Set_Tech_Level", "Lock_Tech", "Unlock_Tech"});
        find(out->uses_object_query_, module.text(), {"Find_All_Objects_Of_Type", "Is_Category", "Has_Property", "Is_Hero"});
    }
    std::uint64_t ordinal = 0;
    for (const auto& sub : subplots) {
        ++ordinal;
        if (sub.script.empty()) continue;
        Entry entry;
        entry.subplot = sub.name;
        entry.script = trimmed(sub.script);
        entry.instance = first_story_script_instance + ordinal;
        std::string path = std::string(story_directory) + entry.script;
        if (lower(path).ends_with(".lua") == false) path += ".lua";
        if (out->modules_.contains(lower(path))) entry.module = std::move(path);
        else out->notes_.push_back(sub.name + ": Lua_Script " + entry.script + " is not a Story module of the mounted data; the sub-plot runs no Lua (WST-53)");
        out->entries_.push_back(std::move(entry));
    }
    return Result::success(std::move(out));
}

const GalacticStoryScripts::Entry* GalacticStoryScripts::find(std::string_view subplot) const noexcept {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.subplot == subplot; });
    return found == entries_.end() ? nullptr : &*found;
}

std::string GalacticStoryScripts::fingerprint() const {
    std::string text = "eawr-galactic-story-scripts-v2";
    const auto field = [&](std::string_view value) { text += std::to_string(value.size()) + ":"; text += value; };
    for (const auto& [path, script] : modules_) {
        field(path);
        const auto digest = script::program_digest(script);
        field(std::string_view(reinterpret_cast<const char*>(digest.data()), digest.size()));
    }
    for (const auto& entry : entries_) { field(entry.subplot); field(entry.script); field(entry.module); field(std::to_string(entry.instance)); }
    // The pinned scoring module runs at every scheduler start, so its bytes are part of the identity (no module: unchanged).
    if (!scoring_module_.empty()) {
        field("scoring-module"); field(scoring_module_);
        for (const auto& [path, script] : scoring_modules_) {
            field(path);
            const auto digest = script::program_digest(script);
            field(std::string_view(reinterpret_cast<const char*>(digest.data()), digest.size()));
        }
    }
    return core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

// GA-08..13: the reads a story script needs to walk the galaxy (a mod's scripted starting forces read every planet, its
// owner and the owner's faction, ask perception equations about it and spawn by combat rating). They read the completed
// world through the story's snapshot reader and the campaign facts, like Find_First_Object; nothing is staged, so a
// campaign whose scripts only read keeps the partitioned story service and its hashes.
// ScoringCallFact on the wire: four handles per object in the call event's parameter, which the scheduler saves with a waiting call.
static auth::Value scoring_call_facts(const std::span<const ScoringCallFact> facts) {
    std::vector<auth::Value> rows;
    for (const auto& fact : facts)
        for (const auto& handle : {auth::Handle{script::foc::handle_game_object, fact.object}, auth::Handle{script::foc::handle_player, fact.owner},
                auth::Handle{script::foc::handle_type, fact.type}, auth::Handle{script::foc::handle_player, fact.killer}})
            rows.push_back(auth::Value{handle});
    return auth::Value{std::move(rows)};
}
static std::optional<ScoringCallFact> scoring_call_fact(const auth::BindingContext& context, const std::uint64_t object) {
    const auto* said = context.call_facts();
    const auto* rows = said ? std::get_if<std::vector<auth::Value>>(&said->data) : nullptr;
    if (!rows) return std::nullopt;
    const auto id = [&](const std::size_t at) {
        const auto* handle = std::get_if<auth::Handle>(&(*rows)[at].data);
        return handle ? handle->id : std::uint64_t{};
    };
    for (std::size_t at = 0; at + 4 <= rows->size(); at += 4)
        if (id(at) == object) return ScoringCallFact{object, static_cast<sim::galactic::PlayerId>(id(at + 1)),
            static_cast<sim::galactic::PlayerId>(id(at + 3)), id(at + 2)};
    return std::nullopt;
}

// GOL-24: consult the ordered batch only for a current-level read. Without a batch or a staged site,
// the script uses the completed world, including in hosts without immediate effects.
static core::Result<std::optional<script::numeric::LuaNumber>> staged_starbase_level(
    const auth::BindingContext& context, sim::galactic::PlanetId planet) {
    using Answer = core::Result<std::optional<script::numeric::LuaNumber>>;
    const auto result = context.query_immediate("galactic.story_starbase_level",
        {auth::Value{auth::Handle{script::foc::handle_game_object, planet}}});
    if (!result && result.error().code != auth::codes::missing_api) return Answer::failure(result.error());
    if (!result || result.value().empty()) return Answer::success(std::nullopt);
    const auto* level = std::get_if<script::numeric::LuaNumber>(&result.value().front().data);
    if (!level) return Answer::failure(problem("invalid staged starbase level"));
    return Answer::success(*level);
}

static core::Result<void> register_story_world_reads(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players,
    const auth::GalacticSnapshotReader& reader) {
    using Values = core::Result<auth::ValueList>;
    const auto handle_at = [](const auth::ValueList& args, std::size_t index, std::uint32_t kind) -> const auth::Handle* {
        const auto* value = args.size() > index ? std::get_if<auth::Handle>(&args[index].data) : nullptr;
        return value && value->kind == kind ? value : nullptr;
    };
    // GA-08: every planet of the galaxy, destroyed ones included, as planet objects, newest first (the original's planet list
    // is filled at its head as the campaign creates its planets in authored order).
    if (auto added = scheduler.register_binding("FindPlanet.Get_All_Planets", [reader](auth::BindingContext&, const auth::ValueList&) -> Values {
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::failure(problem("FindPlanet.Get_All_Planets: the galaxy is not available"));
        std::vector<auth::Value> planets;
        for (const auto& row : snapshot->planets()) planets.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, row.id}});
        std::sort(planets.begin(), planets.end(), [](const auto& a, const auto& b) {
            return std::get<auth::Handle>(a.data).id > std::get<auth::Handle>(b.data).id;
        });
        return Values::success({auth::Value{std::move(planets)}});
    }); !added) return added;
    // GA-09: a planet's owner is its political owner; any other live object answers its own owner; nothing otherwise.
    // What the story batch knows about an object the completed world does not hold yet (GOL-09, #10714): the original's Spawn_Unit hands back a complete object, so every
    // method answers it in the step that made it.
    struct Facts { bool found{}; std::uint64_t owner{}, planet{}, container{}, type{}, original{}; };
    const auto facts_in_step = [](auth::BindingContext& context, std::uint64_t id) -> core::Result<Facts> {
        using Answer = core::Result<Facts>;
        auto answer = context.query_immediate("galactic.story_object_facts", {auth::Value{auth::Handle{script::foc::handle_game_object, id}}});
        if (!answer) return answer.error().code == auth::codes::missing_api ? Answer::success({}) : Answer::failure(answer.error());
        Facts facts;
        if (answer.value().size() != 5) return Answer::success(facts);
        std::array<std::uint64_t, 5> numbers{};
        for (std::size_t i = 0; i < numbers.size(); ++i)
            if (const auto* number = std::get_if<auth::Handle>(&answer.value()[i].data)) numbers[i] = number->id;
        facts = {true, numbers[0], numbers[1], numbers[2], numbers[3], numbers[4]};
        return Answer::success(facts);
    };
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Owner",
            [reader, handle_at, facts_in_step](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        if (!object) return Values::failure(problem("Get_Owner requires an object"));
        if (const auto fact = scoring_call_fact(context, object->id); fact && fact->owner)
            return Values::success({auth::Value{auth::Handle{script::foc::handle_player, fact->owner}}});
        auto staged = context.query_immediate("galactic.story_planet_owner", {args[0]});
        if (staged && !staged.value().empty()) return staged;
        if (!staged && staged.error().code != auth::codes::missing_api) return staged;
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({});
        const auto owner = [](sim::galactic::PlayerId id) {
            // GA-09: no owner (a null player) answers nothing, as for any unknown object.
            return id ? Values::success({auth::Value{auth::Handle{script::foc::handle_player, id}}}) : Values::success({});
        };
        for (const auto& row : snapshot->planets()) if (row.id == object->id) return owner(row.owner);
        for (const auto& actor : snapshot->actor_records())
            if (actor.id == object->id) return actor.dead || actor.delete_pending ? Values::success({}) : owner(actor.owner);
        const auto facts = facts_in_step(context, object->id);
        if (!facts) return Values::failure(facts.error());
        return owner(static_cast<sim::galactic::PlayerId>(facts.value().owner));
    }); !added) return added;
    // GA-23: the star base a planet can build next, as an object type; nothing when it can build none.
    std::map<sim::galactic::PlayerId, std::string> sides;
    for (const auto& player : players.players) sides.emplace(player.id, upper_text(player.faction));
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Next_Starbase_Type",
            [reader, handle_at, sides = std::move(sides), bases = players.starbases, first = players.first_starbases](
                auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* planet = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        const auto snapshot = reader ? reader() : nullptr;
        if (!planet || !snapshot) return Values::failure(problem("Get_Next_Starbase_Type is only valid on planets"));
        const auto& production = snapshot->production();
        if (!production) return Values::failure(problem("Get_Next_Starbase_Type: the galaxy has no production data"));
        for (const auto& row : production->planets) {
            if (row.planet != planet->id) continue;
            sim::galactic::TypeId next{};
            if (row.starbase_type) {
                const auto current = bases.find(row.starbase_type);
                if (current != bases.end()) next = current->second.next;
            } else if (const auto side = sides.find(row.target_owner); side != sides.end()) {
                // The original names the first base of these two factions only; other factions get nothing.
                const auto base = first.find(side->second);
                if (base != first.end()) next = base->second;
            }
            const auto type = next ? bases.find(next) : bases.end();
            if (type == bases.end()) return Values::success({});
            // The next level: none while a star base is being built or above the planet's maximum; level 1 without one.
            std::int64_t level = 0;
            if (row.target_owner) {
                if (!row.starbase_owner) level = row.maximum_space_level > 0 ? 1 : 0;
                else if (row.space_level < 5 && row.space_level < row.maximum_space_level) level = row.space_level + 1;
                for (const auto& queue : row.queues)
                    for (const auto& entry : queue)
                        if (bases.contains(entry.type)) level = 0;
            }
            if (type->second.level > level) return Values::success({});
            return Values::success({auth::Value{auth::Handle{script::foc::handle_type, next}}});
        }
        return Values::failure(problem("Get_Next_Starbase_Type is only valid on planets"));
    }); !added) return added;
    // GA-11: whether the planet is destroyed (the control owner's ruin state).
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Is_Planet_Destroyed",
            [reader, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* planet = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        const auto snapshot = reader ? reader() : nullptr;
        const auto* control = snapshot ? snapshot->control() : nullptr;
        if (!planet || !control) return Values::failure(problem("Is_Planet_Destroyed requires a planet of the galaxy"));
        for (const auto& row : control->planets) if (row.planet == planet->id) return Values::success({auth::Value{row.destroyed}});
        return Values::failure(problem("Is_Planet_Destroyed requires a planet of the galaxy"));
    }); !added) return added;
    // GA-10: the faction identifier in upper case (the data compares Get_Faction_Name() against "EMPIRE", "REBEL", ...),
    // and the faction's Is_Neutral flag.
    std::map<std::uint64_t, std::pair<std::string, bool>> factions;
    for (const auto& player : players.players) factions.emplace(player.id, std::pair{upper_text(player.faction), player.neutral});
    for (const auto neutral : {false, true}) {
        if (auto added = scheduler.register_method(script::foc::handle_player, neutral ? "Is_Neutral" : "Get_Faction_Name",
                [factions, neutral, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
            const auto* player = args.size() == 1 ? handle_at(args, 0, script::foc::handle_player) : nullptr;
            const auto found = player ? factions.find(player->id) : factions.end();
            if (found == factions.end()) return Values::failure(problem(std::string(neutral ? "Is_Neutral" : "Get_Faction_Name")
                + " requires a registered player"));
            return Values::success({neutral ? auth::Value{found->second.second} : auth::Value::text(found->second.first)});
        }); !added) return added;
    }
    // WGA-312: Get_Type answers the object's original type, as a planet's authored type or an actor's original type. The identity is the
    // one Find_Object_Type answers for that name, so the wrapper compares equal to the lookup's.
    // WGP-117: Get_Game_Scoring_Type answers the same for a galactic object, which is never a craft inside a squadron or company.
    for (const std::string method : {"Get_Type", "Get_Game_Scoring_Type"}) {
    if (auto added = scheduler.register_method(script::foc::handle_game_object, method,
            [reader, method, planet_types = players.planet_types, handle_at, facts_in_step](auth::BindingContext& context,
                const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        if (!object) return Values::failure(problem(method + " requires an object"));
        if (const auto planet = planet_types.find(object->id); planet != planet_types.end())
            return Values::success({auth::Value{auth::Handle{script::foc::handle_type, planet->second.second}}});
        if (const auto fact = scoring_call_fact(context, object->id); fact && fact->type)
            return Values::success({auth::Value{auth::Handle{script::foc::handle_type, fact->type}}});
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({});
        for (const auto& actor : snapshot->actor_records())
            if (actor.id == object->id)
                return actor.dead || actor.delete_pending || !actor.original_type ? Values::success({})
                    : Values::success({auth::Value{auth::Handle{script::foc::handle_type, actor.original_type}}});
        const auto facts = facts_in_step(context, object->id);
        if (!facts) return Values::failure(facts.error());
        return facts.value().original
            ? Values::success({auth::Value{auth::Handle{script::foc::handle_type, facts.value().original}}}) : Values::success({});
    }); !added) return added;
    }
    // The story batch's view of an object the completed world does not hold yet: one spawned or assembled earlier in this step.
    // A host without a batch has no such object.
    const auto place_in_step = [](auth::BindingContext& context, std::uint64_t id) -> core::Result<StoryObjectPlace> {
        using Place = core::Result<StoryObjectPlace>;
        auto answer = context.query_immediate("galactic.story_object_planet", {auth::Value{auth::Handle{script::foc::handle_game_object, id}}});
        if (!answer) return answer.error().code == auth::codes::missing_api ? Place::success({}) : Place::failure(answer.error());
        const auto* at = answer.value().size() == 2 ? std::get_if<auth::Handle>(&answer.value()[1].data) : nullptr;
        return Place::success({!answer.value().empty(), at ? at->id : 0});
    };
    // GA-26: Get_Distance(x) from an object to another object, planet or AI target, in galactic positions.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Distance",
            [reader, place_in_step](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto warn = [&context](std::string text) {
            context.report(auth::codes::script_warning, "Get_Distance -- " + std::move(text));
        };
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({});
        const auto position = [&](const auth::Value& value) -> core::Result<std::optional<sim::math::Vec3>> {
            using At = core::Result<std::optional<sim::math::Vec3>>;
            const auto* handle = std::get_if<auth::Handle>(&value.data);
            if (!handle || (handle->kind != script::foc::handle_game_object && handle->kind != handle_story_ai_target))
                return At::success(std::nullopt);
            const auto planets = snapshot->planets();
            const auto planet = [&](std::uint64_t id) -> std::optional<sim::math::Vec3> {
                for (const auto& row : planets) if (row.id == id) return row.position;
                return std::nullopt;
            };
            if (auto at = planet(handle->id)) return At::success(at);
            if (handle->kind == handle_story_ai_target) return At::success(std::nullopt);
            for (const auto& fleet : snapshot->fleets()) if (fleet.id == handle->id) return At::success(fleet.motion.position);
            for (const auto& actor : snapshot->actor_records())
                if (actor.id == handle->id)
                    return At::success(actor.dead || actor.delete_pending ? std::nullopt : planet(actor.planet));
            const auto place = place_in_step(context, handle->id);
            if (!place) return At::failure(place.error());
            if (!place.value().live) return At::success(std::nullopt);
            const auto staged = context.query_immediate("galactic.story_fleet_position", {value});
            if (!staged && staged.error().code != auth::codes::missing_api) return At::failure(staged.error());
            if (!staged || staged.value().empty()) return At::success(planet(place.value().planet));
            sim::math::Vec3 point;
            if (staged.value().size() != 3) return At::failure(problem("invalid staged fleet position"));
            std::size_t index{};
            for (auto* component : {&point.x, &point.y, &point.z}) {
                const auto* number = std::get_if<script::numeric::LuaNumber>(&staged.value()[index++].data);
                if (!number) return At::failure(problem("invalid staged fleet coordinate"));
                const auto fixed = script::numeric::to_fixed(*number);
                if (!fixed) return At::failure(fixed.error());
                *component = fixed.value();
            }
            return At::success(point);
        };
        if (args.empty()) return Values::success({});
        const auto self = position(args[0]);
        if (!self) return Values::failure(self.error());
        if (!self.value()) { warn("this object is already dead."); return Values::success({}); }
        if (args.size() != 2) {
            warn("invalid number of parameters.  Expceted 1, got " + std::to_string(args.size() - 1) + ".");
            return Values::success({});
        }
        const auto other = position(args[1]);
        if (!other) return Values::failure(other.error());
        // The original reports an argument with no position and then measures from the origin.
        if (!other.value()) warn("could not extract a position from parameter 1.");
        return Values::success({auth::Value::number(story_distance(*self.value(), other.value().value_or(story_origin())))});
    }); !added) return added;
    // GA-27: planet Get_Starbase_Level and type Get_Base_Level (SSU-01).
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Starbase_Level",
            [reader, handle_at](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* planet = handle_at(args, 0, script::foc::handle_game_object);
        const auto snapshot = reader ? reader() : nullptr;
        if (planet && snapshot && snapshot->production()) {
            const auto level = staged_starbase_level(context, planet->id);
            if (!level) return Values::failure(level.error());
            if (level.value()) return Values::success({auth::Value::number(*level.value())});
            for (const auto& row : snapshot->production()->planets) if (row.planet == planet->id)
                return Values::success({auth::Value::number(script::numeric::LuaNumber(static_cast<int>(row.space_level)))});
        }
        context.report(auth::codes::script_warning, "Get_Starbase_Level -- This object is not a planet.");
        return Values::success({});
    }); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_type, "Get_Base_Level",
            [bases = players.type_base_levels, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* type = handle_at(args, 0, script::foc::handle_type);
        if (!type) return Values::failure(problem("Get_Base_Level requires a type"));
        const auto found = bases.find(type->id);
        return Values::success({auth::Value::number(script::numeric::LuaNumber(static_cast<int>(found == bases.end() ? 0 : found->second)))});
    }); !added) return added;
    // GA-15: an object is valid while it exists: a planet of the galaxy (destroyed ones too), or an actor neither dead nor deleting.
    // The story batch answers for an object the completed world does not hold yet; a host without a batch has no such object.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Is_Valid",
            [reader, handle_at](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        if (!object) return Values::failure(problem("Is_Valid requires an object"));
        if (scoring_call_fact(context, object->id)) return Values::success({auth::Value{true}});
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({auth::Value{false}});
        for (const auto& row : snapshot->planets()) if (row.id == object->id) return Values::success({auth::Value{true}});
        for (const auto& actor : snapshot->actor_records())
            if (actor.id == object->id) {
                if (actor.dead || actor.delete_pending) return Values::success({auth::Value{false}});
                // The original drops the wrapper's object at Despawn itself, so what this step removed is already invalid.
                auto removed = context.query_immediate("galactic.story_object_removed", args);
                if (!removed) return removed.error().code == auth::codes::missing_api ? Values::success({auth::Value{true}}) : removed;
                const auto* gone = removed.value().empty() ? nullptr : std::get_if<bool>(&removed.value().front().data);
                return Values::success({auth::Value{!gone || !*gone}});
            }
        auto staged = context.query_immediate("galactic.story_object_valid", args);
        if (!staged && staged.error().code == auth::codes::missing_api) return Values::success({auth::Value{false}});
        return staged;
    }); !added) return added;
    // WGP-104: the player with the final blow on an object, the neutral player without one. The galaxy keeps no such record beyond
    // the loss itself, so only the object of a running scoring call has one here.
    sim::galactic::PlayerId neutral{};
    for (const auto& player : players.players) if (player.neutral && !neutral) neutral = player.id;
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Final_Blow_Player",
            [neutral, handle_at](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = handle_at(args, 0, script::foc::handle_game_object);
        if (!object) return Values::failure(problem("Get_Final_Blow_Player requires an object"));
        const auto fact = scoring_call_fact(context, object->id);
        const auto player = fact && fact->killer ? fact->killer : neutral;
        return player ? Values::success({auth::Value{auth::Handle{script::foc::handle_player, player}}}) : Values::success({});
    }); !added) return added;
    // WBF-45: the type's authored score cost, 0 without one.
    if (auto added = scheduler.register_method(script::foc::handle_type, "Get_Score_Cost_Credits",
            [costs = players.type_score_costs, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* type = handle_at(args, 0, script::foc::handle_type);
        const auto found = type ? costs.find(type->id) : costs.end();
        return Values::success({auth::Value::number(found == costs.end() ? script::numeric::LuaNumber(0) : script::numeric::from_fixed(found->second))});
    }); !added) return added;
    // GA-06: Mark_Parent_Mode_Object_For_Death marks the counterpart an object has in the mode its battle came from. A galactic object
    // has none, so in a campaign the call does nothing and answers nothing.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Mark_Parent_Mode_Object_For_Death",
            [](auth::BindingContext&, const auth::ValueList&) -> Values { return Values::success({}); }); !added) return added;
    // GA-16: the parent of a live actor is the object holding it (a transport, a fleet); an actor nothing holds is parented to its
    // planet. A planet, and a dead or unknown object, answer nothing.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Parent_Object",
            [reader, handle_at, facts_in_step](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        if (!object) return Values::failure(problem("Get_Parent_Object requires an object"));
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({});
        for (const auto& actor : snapshot->actor_records()) {
            if (actor.id != object->id) continue;
            if (actor.dead || actor.delete_pending) return Values::success({});
            const auto parent = actor.container && actor.container != actor.id ? actor.container : actor.planet;
            return parent ? Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, parent}}}) : Values::success({});
        }
        const auto facts = facts_in_step(context, object->id);
        if (!facts) return Values::failure(facts.error());
        const auto parent = facts.value().container && facts.value().container != object->id ? facts.value().container : facts.value().planet;
        return parent ? Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, parent}}}) : Values::success({});
    }); !added) return added;
    // GOL-23: the object scripts' Can_Move, by the same rule. The story batch answers; a host without one reads the completed world.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Can_Move",
            [reader, handle_at](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = handle_at(args, 0, script::foc::handle_game_object);
        if (!object) return Values::failure(problem("Can_Move requires an object"));
        auto staged = context.query_immediate("galactic.object_can_move", {args.front()});
        if (staged || staged.error().code != auth::codes::missing_api) return staged;
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({});
        const auto row_of = [](const auto& rows, std::uint64_t id) { // every table ascends by identity
            const auto at = std::lower_bound(rows.begin(), rows.end(), id, [](const auto& row, std::uint64_t key) { return row.id < key; });
            return at != rows.end() && at->id == id ? &*at : nullptr;
        };
        const auto planets = snapshot->planets();
        if (row_of(planets, object->id)) return Values::success({auth::Value{false}});
        const auto answer = galactic_can_move(row_of(snapshot->actor_records(), object->id), row_of(snapshot->fleets(), object->id),
            [&](std::uint64_t id) { return id && row_of(planets, id) != nullptr; });
        return answer ? Values::success({auth::Value{*answer}}) : Values::success({});
    }, auth::ScriptScheduler::MethodArguments::object_only); !added) return added;
    // GA-06: Get_Planet_Location walks up the object's containers to the first planet: a live actor answers the planet it is at; a planet
    // (no container) and a dead or unknown object answer nothing.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Get_Planet_Location",
            [reader, handle_at, place_in_step](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto* object = args.size() == 1 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
        if (!object) return Values::failure(problem("Get_Planet_Location requires an object"));
        const auto snapshot = reader ? reader() : nullptr;
        if (!snapshot) return Values::success({});
        for (const auto& actor : snapshot->actor_records())
            if (actor.id == object->id)
                return actor.dead || actor.delete_pending || !actor.planet ? Values::success({})
                    : Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, actor.planet}}});
        for (const auto& planet : snapshot->planets()) if (planet.id == object->id) return Values::success({});
        const auto place = place_in_step(context, object->id);
        if (!place) return Values::failure(place.error());
        return place.value().planet ? Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, place.value().planet}}})
            : Values::success({});
    }); !added) return added;
    // EX-56: Is_Category(names) is true when any named category bit overlaps the object's current type's categories; an unknown name is
    // an error. Needs the category vocabulary (built when a mounted script names Find_All_Objects_Of_Type or Is_Category); a planet
    // uses the category data of its authored type.
    if (players.object_query_catalog) {
        for (const bool property : {false, true}) {
        const std::string method = property ? "Has_Property" : "Is_Category";
        if (auto added = scheduler.register_method(script::foc::handle_game_object, method,
                [reader, property, method, catalog = players.object_query_catalog, planet_types = players.planet_types, handle_at, facts_in_step](
                    auth::BindingContext& context, const auth::ValueList& args) -> Values {
            const std::string kind = property ? "property" : "category";
            const auto* object = args.size() == 2 ? handle_at(args, 0, script::foc::handle_game_object) : nullptr;
            const auto* names = args.size() == 2 ? std::get_if<std::string>(&args[1].data) : nullptr;
            if (!object || !names) return Values::failure(problem(method + " requires an object and a " + kind + " name"));
            const auto wanted = parse_name_mask(property ? catalog->properties : catalog->categories, *names);
            if (!wanted) return Values::failure(problem(method + ": unknown " + kind + " name"));
            const auto mask = property ? &GalacticObjectQueryType::properties : &GalacticObjectQueryType::categories;
            const auto snapshot = reader ? reader() : nullptr;
            if (!snapshot) return Values::failure(problem(method + ": the galaxy is not available"));
            if (const auto planet = planet_types.find(object->id); planet != planet_types.end()) {
                const auto type = catalog->types.find(planet->second.second);
                if (type == catalog->types.end() || !type->second.qualified)
                    return Values::failure(problem(method + ": the planet type has no " + kind + " data"));
                return Values::success({auth::Value{(type->second.*mask & *wanted) != 0}});
            }
            const auto answer = [&](sim::galactic::TypeId current) -> Values {
                const auto type = catalog->types.find(current);
                if (type == catalog->types.end() || !type->second.qualified)
                    return Values::failure(problem(method + ": the object's type has no " + kind + " data"));
                return Values::success({auth::Value{(type->second.*mask & *wanted) != 0}});
            };
            for (const auto& actor : snapshot->actor_records())
                if (actor.id == object->id) return answer(actor.current_type);
            const auto facts = facts_in_step(context, object->id);
            if (!facts) return Values::failure(facts.error());
            if (facts.value().found) return answer(facts.value().type);
            return Values::failure(problem(method + " requires a live object with " + kind + " data"));
        }); !added) return added;
        }
        // WTA-36: Type.Is_Hero; it reads no argument.
        if (auto added = scheduler.register_method(script::foc::handle_type, "Is_Hero",
                [catalog = players.object_query_catalog, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
            const auto* type = handle_at(args, 0, script::foc::handle_type);
            if (!type) return Values::failure(problem("Is_Hero requires a type"));
            const auto found = catalog->types.find(type->id);
            if (found == catalog->types.end() || !found->second.qualified)
                return Values::failure(problem("Is_Hero: the type has no unit data"));
            return Values::success({auth::Value{found->second.hero}});
        }); !added) return added;
    }
    // RGC-30: Get_Name answers the stored type name, which the XML parser keeps in upper case. Any type this host knows (placed, unplaced, planet).
    {
        std::map<sim::galactic::TypeId, std::string> type_names;
        for (const auto* rows : {&players.types, &players.unplaced_types})
            for (const auto& [name, id] : *rows) type_names.try_emplace(id, name);
        for (const auto& [planet, row] : players.planet_types) { static_cast<void>(planet); type_names.try_emplace(row.second, row.first); }
        if (auto added = scheduler.register_method(script::foc::handle_type, "Get_Name", [type_names = std::move(type_names), handle_at](
                auth::BindingContext&, const auth::ValueList& args) -> Values {
            const auto* type = args.size() == 1 ? handle_at(args, 0, script::foc::handle_type) : nullptr;
            if (!type) return Values::failure(problem("Get_Name requires a type"));
            const auto found = type_names.find(type->id);
            return found == type_names.end() ? Values::success({}) : Values::success({auth::Value::text(upper_text(found->second))});
        }); !added) return added;
    }
    // Player.Get_ID: the player's identity number (the same answer the scoring and battle hosts give), for a registered player.
    if (auto added = scheduler.register_method(script::foc::handle_player, "Get_ID",
            [factions, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* player = args.size() == 1 ? handle_at(args, 0, script::foc::handle_player) : nullptr;
        if (!player || !factions.contains(player->id)) return Values::failure(problem("Get_ID requires a registered player"));
        return Values::success({auth::Value::number(script::numeric::LuaNumber(static_cast<int>(player->id)))});
    }); !added) return added;
    if (auto added = register_game_message(scheduler); !added) return added;
    // WST-125..127: the type's lock and affiliation questions, answered from the published production setup (the player's
    // build lists and the type's authored initial lock and affiliation).
    for (const auto& [method, number] : std::array<std::pair<std::string_view, int>, 3>{{
            {"Is_Build_Locked", 0}, {"Is_Obsolete", 1}, {"Is_Affiliated_With", 2}}}) {
        if (auto added = scheduler.register_method(script::foc::handle_type, std::string(method),
                [reader, method, number](auth::BindingContext&, const auth::ValueList& args) -> Values {
            const auto* type = args.size() == 2 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
            const auto* player = args.size() == 2 ? std::get_if<auth::Handle>(&args[1].data) : nullptr;
            if (!type || type->kind != script::foc::handle_type || !player || player->kind != script::foc::handle_player)
                return Values::failure(problem("Type." + std::string(method) + " requires one player"));
            const auto snapshot = reader ? reader() : nullptr;
            const auto* production = snapshot && snapshot->production() ? &*snapshot->production() : nullptr;
            if (!production) return Values::failure(problem(std::string(method) + ": the production setup is not available"));
            const auto owner = std::find_if(production->players.begin(), production->players.end(),
                [&](const auto& row) { return row.player == player->id; });
            if (owner == production->players.end()) return Values::failure(problem(std::string(method) + ": the player has no production account"));
            const auto registered = std::lower_bound(production->technology_types.begin(), production->technology_types.end(), type->id,
                [](const auto& row, auto id) { return row.type < id; });
            const bool known = registered != production->technology_types.end() && registered->type == type->id;
            const auto listed = [&](const std::vector<sim::galactic::TypeId>& list) { return std::binary_search(list.begin(), list.end(), type->id); };
            bool answer{};
            if (number == 0) answer = known && registered->initially_locked && !listed(owner->unlocked);
            else if (number == 1) answer = listed(owner->locked);
            else answer = known && std::binary_search(registered->affiliated_players.begin(), registered->affiliated_players.end(), owner->player);
            return Values::success({auth::Value{answer}});
        }); !added) return added;
    }
    // GA-12: the type's combat power metric.
    if (auto added = scheduler.register_method(script::foc::handle_type, "Get_Combat_Rating",
            [ratings = players.type_combat_ratings, handle_at](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* type = args.size() == 1 ? handle_at(args, 0, script::foc::handle_type) : nullptr;
        const auto found = type ? ratings.find(type->id) : ratings.end();
        if (found == ratings.end()) return Values::failure(problem("Get_Combat_Rating requires a type with a combat power metric"));
        return Values::success({auth::Value::number(found->second)});
    }); !added) return added;
    if (auto added = scheduler.register_method(handle_story_neutralizer, "Get_Owner",
            [](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* self = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        if (!self || self->kind != handle_story_neutralizer) return Values::failure(problem("Get_Owner requires an object"));
        return Values::success({auth::Value{auth::Handle{script::foc::handle_player, self->id}}});
    }); !added) return added;
    if (auto added = scheduler.register_method(handle_story_neutralizer, "Get_Type",
            [](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto* self = args.size() == 1 ? std::get_if<auth::Handle>(&args[0].data) : nullptr;
        if (!self || self->kind != handle_story_neutralizer) return Values::failure(problem("Get_Type requires an object"));
        return Values::success({auth::Value{auth::Handle{script::foc::handle_type, self->aux}}});
    }); !added) return added;
    // WGCH-223: Activate_Ability() or Activate_Ability(type) on a fleet or one of its ships. The type is a type wrapper
    // or a type name.
    std::map<std::string, sim::galactic::TypeId> ability_types;
    for (const auto& [name, id] : players.types) ability_types.try_emplace(lower(name), id);
    for (const auto& [name, id] : players.unplaced_types) ability_types.try_emplace(lower(name), id);
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Activate_Ability",
            [ability_types = std::move(ability_types)](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto warn = [&context](std::string text) {
            context.report(auth::codes::script_warning, std::move(text));
            return Values::success({});
        };
        if (args.empty()) return Values::failure(problem("Activate_Ability requires a game object"));
        if (args.size() > 2)
            return warn("Activate_Ability_Galactic -- invalid number of parameters. Expected 0 or 1, got "
                + std::to_string(args.size() - 1) + ".");
        auth::ValueList request{args.front()};
        if (args.size() == 2) {
            if (const auto* type = std::get_if<auth::Handle>(&args[1].data); type && type->kind == script::foc::handle_type)
                request.push_back(args[1]);
            else if (const auto* name = std::get_if<std::string>(&args[1].data)) {
                const auto found = ability_types.find(lower(*name));
                if (found == ability_types.end()) return warn("Activate_Ability: unknown object type " + *name + ".");
                request.push_back(auth::Value{auth::Handle{script::foc::handle_type, found->second}});
            } else return warn("Activate_Ability: invalid type for parameter 1. Expected object type.");
        }
        auto answer = context.apply_immediate("galactic.story_activate_ability", request);
        if (answer && !answer.value().empty()) {
            if (const auto* text = std::get_if<std::string>(&answer.value().front().data)) return warn(*text);
        }
        return answer;
    }); !added) return added;
    // GA-06: exactly one Boolean, a script error otherwise.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Set_Check_Contested_Space",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (args.size() != 2 || !std::get_if<bool>(&args[1].data))
            return Values::failure(problem("Set_Check_Contested_Space expects one Boolean"));
        return context.apply_immediate("galactic.story_contested_check", args);
    }); !added) return added;
    // WST-98 (legacy #6826): Assemble_Fleet(list), checked here and assembled by the story batch (galactic.assemble_fleet), which
    // sees the units spawned earlier in the same step and stages a lift in call order.
    if (auto added = scheduler.register_binding("Assemble_Fleet", [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (auto wrong = script::foc::fleet_assembly_argument_error(args)) return script_error_exit(context, std::move(*wrong));
        return context.apply_immediate("galactic.assemble_fleet", args);
    }); !added) return added;
    // GA-25: planet Change_Owner(player): the argument count is checked first (TL-12); the batch does the rest.
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Change_Owner",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (args.size() != 2)
            return script_error_exit(context, "Change_Owner -- invalid number of parameters.  Expected 1, got " + std::to_string(args.size() - 1) + ".");
        auto result = context.apply_immediate("galactic.story_change_owner", args);
        if (!result) return result;
        if (!result.value().empty())
            if (const auto* text = std::get_if<std::string>(&result.value().front().data)) context.report(auth::codes::script_warning, *text);
        return Values::success({});
    }); !added) return added;
    // WST-57: galactic fleet Move_To, its movement block (IsFinished, Result) and Invade, run by the story batch
    // (galactic.story_move, galactic.story_move_poll, galactic.story_invade). The block's warnings go to the script's report.
    std::map<sim::galactic::PlanetId, std::string> planet_names;
    for (const auto& [name, id] : players.planets) planet_names.try_emplace(id, name);
    const auto warned = [planet_names](auth::BindingContext& context, Values result) -> Values {
        if (!result || result.value().size() != 4) return result;
        const auto* kind = std::get_if<std::string>(&result.value()[1].data);
        const auto name = [&](const auth::Value& value) {
            const auto* handle = std::get_if<auth::Handle>(&value.data);
            const auto found = handle ? planet_names.find(handle->id) : planet_names.end();
            return found != planet_names.end() ? found->second : handle ? "planet " + std::to_string(handle->id) : std::string("?");
        };
        if (kind && *kind == "no_path")
            context.report(auth::codes::script_warning, "Move_To -- Unable to find a path from " + name(result.value()[2]) + " to "
                + name(result.value()[3]) + ".");
        else if (kind) context.report(auth::codes::script_warning, "Move_To -- the fleet doesn't appear to be on a planet.");
        result.value().resize(1);
        return result;
    };
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Move_To",
            [warned](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        return warned(context, context.apply_immediate("galactic.story_move", args));
    }); !added) return added;
    if (auto added = scheduler.register_method(handle_story_movement, "IsFinished",
            [warned](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        return warned(context, context.apply_immediate("galactic.story_move_poll", args));
    }); !added) return added;
    if (auto added = scheduler.register_method(handle_story_movement, "Result",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        return context.query_immediate("galactic.story_move_fleet", args);
    }); !added) return added;
    if (auto added = scheduler.register_method(script::foc::handle_game_object, "Invade",
            [](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (args.size() != 1)
            return script_error_exit(context, "Invade -- invalid number of parameters.  Expected 0, got " + std::to_string(args.size() - 1) + ".");
        auto result = context.apply_immediate("galactic.story_invade", args);
        if (!result) return result;
        // WST-55: the original lands inside the call, so the order keeps its place among the script's Story_Events.
        if (result.value().size() == 2) context.issue_command(std::string(verb_story_invade), std::move(result).value());
        else if (!result.value().empty())
            if (const auto* text = std::get_if<std::string>(&result.value().front().data)) context.report(auth::codes::script_warning, *text);
        return Values::success({});
    }); !added) return added;
    // GA-13: EvaluatePerception(name, player[, object]) uses the completed world plus staged story reads (GOL-24). A planet
    // is itself; another object stands for the planet it is on. A wrong argument or a name no equation defines is a script error
    // of the original (WGA-422, L-61): no value, the thread runs on, then the script ends. A lookup this host cannot answer ends
    // the asking thread only, since the original would have answered it.
    std::map<std::string, sim::galactic::TypeId, std::less<>> type_ids;
    for (const auto* list : {&players.types, &players.unplaced_types})
        for (const auto& [name, id] : *list) {
            const auto [at, inserted] = type_ids.try_emplace(upper_text(name), id);
            if (!inserted && id < at->second) at->second = id;
        }
    std::map<sim::galactic::PlanetId, std::string> planet_types;
    for (const auto& [name, id] : players.planets) planet_types.emplace(id, upper_text(name));
    // WST-133: FindTarget.Reachable_Target and the AI target it answers: Get_Game_Object is its planet, Is_Valid is true while
    // the planet exists.
    const auto facts = std::make_shared<const StoryTargetFacts>(StoryTargetFacts{make_story_route_cache(), players, type_ids, planet_types});
    if (auto added = scheduler.register_binding("FindTarget.Reachable_Target",
            [reader, facts, place_in_step](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        const auto snapshot = reader ? reader() : nullptr;
        return story_reachable_target(*facts, context, args, snapshot, [&](std::uint64_t id) -> core::Result<StoryObjectPlace> {
            using Place = core::Result<StoryObjectPlace>;
            for (const auto& planet : snapshot->planets()) if (planet.id == id) return Place::success({true, id});
            for (const auto& actor : snapshot->actor_records())
                if (actor.id == id) return actor.dead || actor.delete_pending ? Place::success({}) : Place::success({true, actor.planet});
            return place_in_step(context, id);
        });
    }); !added) return added;
    if (auto added = scheduler.register_binding("Find_Path",
            [reader, facts](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        return story_find_path(*facts, context, args, reader ? reader() : nullptr);
    }); !added) return added;
    const auto target_planet = [reader, handle_at](const auth::ValueList& args, std::string_view method) -> core::Result<std::optional<std::uint64_t>> {
        using Planet = core::Result<std::optional<std::uint64_t>>;
        const auto* target = args.size() == 1 ? handle_at(args, 0, handle_story_ai_target) : nullptr;
        if (!target) return Planet::failure(problem(std::string(method) + " takes no arguments"));
        const auto snapshot = reader ? reader() : nullptr;
        if (snapshot) for (const auto& row : snapshot->planets()) if (row.id == target->id) return Planet::success(target->id);
        return Planet::success(std::nullopt);
    };
    if (auto added = scheduler.register_method(handle_story_ai_target, "Get_Game_Object",
            [target_planet](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto planet = target_planet(args, "Get_Game_Object");
        if (!planet) return Values::failure(planet.error());
        return planet.value() ? Values::success({auth::Value{auth::Handle{script::foc::handle_game_object, *planet.value()}}}) : Values::success({});
    }); !added) return added;
    if (auto added = scheduler.register_method(handle_story_ai_target, "Is_Valid",
            [target_planet](auth::BindingContext&, const auth::ValueList& args) -> Values {
        const auto planet = target_planet(args, "Is_Valid");
        return planet ? Values::success({auth::Value{planet.value().has_value()}}) : Values::failure(planet.error());
    }); !added) return added;
    return scheduler.register_binding("EvaluatePerception", [reader, handle_at, perception = players.perception,
            incomes = players.planet_base_income, seed = players.seed, logical_fps = players.logical_fps,
            type_ids = std::move(type_ids), planet_types = std::move(planet_types),
            script_world = players.script_world](auth::BindingContext& context, const auth::ValueList& args) -> Values {
        if (args.size() != 2 && args.size() != 3)
            return script_error_exit(context, "EvaluatePerception -- expected 2 or 3 parameters, got " + std::to_string(args.size()));
        const auto* name = std::get_if<std::string>(&args[0].data);
        if (!name) return script_error_exit(context, "EvaluatePerception -- parameter 1 is not a string");
        const auto snapshot = reader ? reader() : nullptr;
        if (!perception || !snapshot) {
            auto error = problem("EvaluatePerception is not available to story scripts: no perception equations are mounted");
            error.code = std::string(auth::codes::missing_api);
            return Values::failure(std::move(error));
        }
        if (!perception->has_equation(*name)) return script_error_exit(context, "EvaluatePerception -- unrecognised perception function " + *name);
        const auto* player = handle_at(args, 1, script::foc::handle_player);
        if (!player) return script_error_exit(context, "EvaluatePerception -- parameter 2 is not a player");
        std::optional<sim::galactic::PlanetId> target;
        if (args.size() > 2) {
            // The original also takes an AI target here, which this host does not answer yet: that ends the thread only.
            if (handle_at(args, 2, handle_story_ai_target)) return Values::failure(problem("EvaluatePerception: an AI target as parameter 3 is not supported"));
            const auto* object = handle_at(args, 2, script::foc::handle_game_object);
            if (!object) return script_error_exit(context, "EvaluatePerception -- parameter 3 is neither an object nor a target");
            const auto planets = snapshot->planets();
            if (std::any_of(planets.begin(), planets.end(), [&](const auto& row) { return row.id == object->id; })) target = object->id;
            else for (const auto& actor : snapshot->actor_records())
                if (actor.id == object->id) { target = actor.planet; break; }
            if (!target) return Values::failure(problem("EvaluatePerception: parameter 3 is not an object of the galaxy"));
        }
        std::string why;
        std::uint64_t visited = 0;
        std::optional<GalacticScriptView> general;
        // GOL-22: an evaluator script this call reaches sees the caller's own GlobalValue writes.
        struct Staged final : GalacticScriptStaged {
            auth::BindingContext& context;
            explicit Staged(auth::BindingContext& caller) : context(caller) {}
            std::optional<std::optional<auth::Value>> global_value(const std::string& key) const override {
                return context.staged_global_value(key);
            }
            core::Result<std::optional<script::numeric::LuaNumber>> starbase_level(sim::galactic::PlanetId planet) const override {
                return staged_starbase_level(context, planet);
            }
        };
        const Staged own(context);
        if (script_world) general.emplace(*script_world, snapshot);
        const auto value = perception->evaluate(*name, static_cast<sim::galactic::PlayerId>(player->id), target, *snapshot,
            seed, why, visited, &incomes, &type_ids, logical_fps, &planet_types, general ? &*general : nullptr, &own);
        if (!value) {
            auto error = problem("EvaluatePerception(" + *name + "): " + why);
            error.code = std::string(auth::codes::unsupported_api);
            return Values::failure(std::move(error));
        }
        return Values::success({auth::Value::number(*value)});
    });
}

core::Result<auth::ScriptScheduler> create_galactic_story_scheduler(const GalacticStoryScripts& content, auth::SessionConfig base,
    bool multiplayer, const GalacticStoryPlayers& players, auth::GalacticSnapshotReader reader,
    auth::GlobalValueReader globals, const std::shared_ptr<GalacticStoryLink>& link_in,
    const std::shared_ptr<std::map<std::string, auth::Value>>& deferred_seed) {
    if (!deferred_seed) content.evaluate_scoring_definitions(base, multiplayer, players, reader);
    // #9324: a campaign with a scoring module runs it resident in this scheduler, so its modules and directory are on the path.
    std::vector<std::string> directories{std::string(library_prefix_directory), std::string(story_directory)};
    if (!content.scoring_module().empty()) directories.push_back(std::string(miscellaneous_directory));
    return build_story_scheduler(content, std::move(base), multiplayer, players, std::move(reader), std::move(globals), link_in,
        std::move(directories), deferred_seed);
}

// Whether a script this campaign runs (a plot's, the scoring module, or a module one of them reaches through literal requires)
// names `symbol`. The mounted library is pinned whole, so naming it anywhere there says nothing.
static bool running_scripts_name(const GalacticStoryScripts& content, const std::string_view symbol) {
    std::vector<std::string> open;
    std::set<std::string> seen;
    const auto reach = [&](std::string path) { if (seen.insert(path).second) open.push_back(std::move(path)); };
    for (const auto& entry : content.entries()) if (!entry.module.empty()) reach(lower(entry.module));
    if (!content.scoring_module().empty()) reach(lower(content.scoring_module()));
    while (!open.empty()) {
        const std::string path = std::move(open.back());
        open.pop_back();
        for (const auto* modules : {&content.modules(), &content.scoring_modules()}) {
            const auto found = modules->find(path);
            if (found == modules->end()) continue;
            const script::SearchableScript searchable(found->second);
            if (searchable.text().find(symbol) != std::string_view::npos) return true;
            each_required_name(searchable.text(), [&](const std::string_view name) {
                for (const auto directory : {library_prefix_directory, story_directory, miscellaneous_directory})
                    if (auto folded = auth::ModuleManifest::fold_parent_steps(std::string(directory) + std::string(name) + ".lua"))
                        reach(lower(*folded));
            });
        }
    }
    return false;
}

static core::Result<auth::ScriptScheduler> build_story_scheduler(const GalacticStoryScripts& content, auth::SessionConfig base,
    bool multiplayer, const GalacticStoryPlayers& players, auth::GalacticSnapshotReader reader,
    auth::GlobalValueReader globals, const std::shared_ptr<GalacticStoryLink>& link_in, std::vector<std::string> directories,
    std::shared_ptr<std::map<std::string, auth::Value>> deferred_seed) {
    using Result = core::Result<auth::ScriptScheduler>;
    const auto link = link_in ? link_in : std::make_shared<GalacticStoryLink>();
    // An uncaught error ends the failing thread or call of a story script, not the script.
    base.retire_on_lua_error = false;
    base.preserve_output_on_lua_error = true; // as the object host (#9552)
    base.label = "story";
    // Only scripted campaigns change anything: a story scheduler without scripts keeps its previous identity and hash.
    if (!content.runs_scripts()) return auth::ScriptScheduler::create(std::move(base), {});
    // Keep a deterministic runaway guard with headroom for mod story services and their host work.
    base.quotas.instructions_per_service = 200'000'000;
    // A selector menu re-clicks every button on each choice (Tactics Reborn's GCMenu stages about 1,500 story events per
    // Set_Button_Availability and calls it several times in one service: 5,564 commands in its busiest one), where the original posts
    // events without a per-service cap. The default of 4,096 ended that script at its first service; this is a bound against a
    // runaway loop, not a rule. GUI requests are coalesced per call kind and component (BindingContext::issue_presentation_coalesced),
    // so they stay far below it.
    base.quotas.staged_commands = story_staged_limit;
    base.script_directories = std::move(directories);
    auth::ModuleManifest manifest;
    for (const auto& [path, bytes] : content.modules())
        if (auto added = manifest.add(path, bytes); !added) return Result::failure(added.error());
    for (const auto& [path, bytes] : content.scoring_modules())
        if (!content.modules().contains(path))
            if (auto added = manifest.add(path, bytes); !added) return Result::failure(added.error());
    if (auto added = manifest.add(story_random::distribution_module, std::string(story_random::distribution_source)); !added) return Result::failure(added.error());
    if (auto added = manifest.add(player_module, std::string(player_source)); !added) return Result::failure(added.error());
    // GOL-18: admitted only where a script this campaign runs can name it. The module set is part of a script save's identity, so
    // the saves of a campaign that never uses a weighted list keep loading.
    const bool weighted_lists = running_scripts_name(content, "WeightedTypeList");
    if (weighted_lists)
        if (auto added = manifest.add(weighted_list_module, std::string(weighted_list_source)); !added) return Result::failure(added.error());
    auto scheduler = auth::ScriptScheduler::create(std::move(base), std::move(manifest));
    if (!scheduler) return scheduler;
    // #7073: the scoring definitions' values are the registry's starting values for the story scripts; any write replaces them.
    auth::GlobalValueInstanceReader scoped_globals;
    if (deferred_seed || !content.initial_globals().empty()) {
        if (!deferred_seed) deferred_seed = std::make_shared<std::map<std::string, auth::Value>>(content.initial_globals());
        scoped_globals = [live = std::move(globals), start = std::move(deferred_seed), scorer = content.scoring_instance()](
            std::uint64_t instance, const std::string& key) -> std::optional<auth::Value> {
            if (live) if (auto found = live(key)) return found;
            if (instance == scorer) return std::nullopt;
            const auto seeded = start->find(key);
            return seeded == start->end() ? std::nullopt : std::optional<auth::Value>(seeded->second);
        };
    }
    if (auto added = auth::register_shared_global_values(scheduler.value(), std::move(globals), std::move(scoped_globals)); !added)
        return Result::failure(added.error());
    if (auto added = auth::register_string_compare(scheduler.value()); !added) return Result::failure(added.error());
    if (auto added = register_weighted_lists(scheduler.value()); !added) return Result::failure(added.error());
    if (auto added = register_service_wrapper(scheduler.value()); !added) return Result::failure(added.error());
    // RGC-190..199: the weighted list and the two random calls. Everything else the stock and mod story starts need
    // that this host does not implement faults by name below.
    if (auto added = story_random::register_story_random(scheduler.value(), multiplayer); !added) return Result::failure(added.error());
    // WST-91/92/93 and the project deviation live in make_player_lookup, shared with the object-script host.
    if (auto added = scheduler.value().register_binding("EAWR_Story_Player.Lookup", make_player_lookup(players, multiplayer)); !added)
        return Result::failure(added.error());
    std::map<std::uint64_t, std::string> difficulties;
    for (const auto& player : players.players) {
        const auto level = lower(player.difficulty);
        difficulties.emplace(player.id, level == "easy" ? "Easy" : level == "normal" ? "Normal" : level == "hard" ? "Hard" : player.difficulty);
    }
    // #7101 (L-51, GA-04): the active mode's name; the galactic story host only ever runs in the galactic mode.
    if (auto added = scheduler.value().register_binding("Get_Game_Mode", [](auth::BindingContext&, const auth::ValueList&) {
        return core::Result<auth::ValueList>::success({auth::Value::text("Galactic")});
    }); !added) return Result::failure(added.error());

    if (auto added = register_player_is_human(scheduler.value(), players, reader); !added) return Result::failure(added.error());
    if (auto added = register_player_name(scheduler.value(), players); !added) return Result::failure(added.error());
    if (auto added = register_type_reach(scheduler.value(), players); !added) return Result::failure(added.error());
    if (auto added = register_type_tech_level(scheduler.value(), players); !added) return Result::failure(added.error());
    if (auto added = register_type_build_cost(scheduler.value(), players); !added) return Result::failure(added.error());
    // The base library's event pump asks this after every event it runs (no debugger is attached).
    if (auto added = scheduler.value().register_binding("Script.Debug_Should_Issue_Event_Alert",
            [](auth::BindingContext&, const auth::ValueList&) {
        return core::Result<auth::ValueList>::success({auth::Value{false}});
    }); !added) return Result::failure(added.error());
    // #7132: the player reads and effects the mods' story scripts make. Reads answer the published snapshot with what this service has set and
    // paid (#13530); effects are staged as a story reward the session applies in its ordered commit (verb_story_effect), never written from Lua.
    {
        std::map<std::uint64_t, std::string> factions_by_player;
        for (const auto& player : players.players) factions_by_player.emplace(player.id, player.faction);
        std::map<std::uint64_t, std::string> type_names_by_id;
        for (const auto& [name, id] : players.types) type_names_by_id.try_emplace(id, name);
        const auto registered_player = [factions = factions_by_player](const auth::ValueList& arguments, std::string_view api)
                -> core::Result<std::uint64_t> {
            const auto* self = arguments.empty() ? nullptr : std::get_if<auth::Handle>(&arguments.front().data);
            if (!self || self->kind != script::foc::handle_player || !factions.contains(self->id))
                return core::Result<std::uint64_t>::failure(problem(std::string(api) + " requires a registered player"));
            return core::Result<std::uint64_t>::success(self->id);
        };
        for (const auto& [method, credits] : std::array<std::pair<std::string_view, bool>, 2>{{{"Get_Credits", true}, {"Get_Tech_Level", false}}}) {
            if (auto added = scheduler.value().register_method(script::foc::handle_player, std::string(method),
                [registered_player, snapshot_reader = reader, credits, method](auth::BindingContext& context, const auth::ValueList& arguments) {
                    using ReadResult = core::Result<auth::ValueList>;
                    const auto player = registered_player(arguments, method);
                    if (!player) return ReadResult::failure(player.error());
                    const auto snapshot = snapshot_reader ? snapshot_reader() : nullptr;
                    const auto* economy = snapshot && snapshot->player_economy() ? &*snapshot->player_economy() : nullptr;
                    if (!economy) return ReadResult::failure(problem(std::string(method) + ": the galactic economy is not available"));
                    for (const auto& row : economy->players) {
                        if (row.player != player.value()) continue;
                        // The balance and the level as the calls of this service have left them. A scheduler without an ordered world host has none.
                        auto now = context.query_immediate(credits ? "galactic.credits" : "galactic.tech_level", {arguments.front()});
                        if (now || now.error().code != auth::codes::missing_api) return now;
                        if (credits) return ReadResult::success({auth::Value::number(script::numeric::from_fixed(row.credits))});
                        return ReadResult::success({auth::Value::number(script::numeric::LuaNumber(static_cast<int>(row.current_tech)))});
                    }
                    return ReadResult::failure(problem(std::string(method) + ": the player has no account"));
                }); !added) return Result::failure(added.error());
        }
        const auto stage = [registered_player, factions = factions_by_player, type_names = type_names_by_id](
                auth::BindingContext& context, const auth::ValueList& arguments, std::string_view api, std::string reward, bool type_argument)
                -> core::Result<auth::ValueList> {
            using StageResult = core::Result<auth::ValueList>;
            const auto player = registered_player(arguments, api);
            if (!player) return StageResult::failure(player.error());
            std::string first, second;
            if (type_argument) {
                const auto* type = arguments.size() == 2 ? std::get_if<auth::Handle>(&arguments[1].data) : nullptr;
                if (!type || type->kind != script::foc::handle_type || !type_names.contains(type->id)) {
                    // WST-126a: reported, the script's exit flag is set and this thread runs on.
                    context.report(auth::codes::invalid_request, std::string(api) + " requires a registered object type");
                    context.request_exit();
                    return StageResult::success({});
                }
                first = type_names.at(type->id);
            } else {
                if (arguments.size() != 2) return StageResult::failure(problem(std::string(api) + " requires one argument"));
                const auto* level = std::get_if<script::numeric::LuaNumber>(&arguments[1].data);
                const auto value = level ? script::numeric::to_fixed(*level) : core::Result<sim::math::Fixed>::failure(problem("not a number"));
                if (!value || value.value().raw() < 0 || value.value().raw() % sim::math::Fixed::scale != 0)
                    return StageResult::failure(problem(std::string(api) + " requires a non-negative whole level"));
                first = factions.at(player.value());
                second = std::to_string(value.value().raw() / sim::math::Fixed::scale);
            }
            if (auto kept = keep_technology_entry(context, reward, player.value(), first, second); !kept) return kept;
            context.issue_command(std::string(verb_story_effect), {auth::Value::text(std::move(reward)), auth::Value::text(std::to_string(player.value())),
                auth::Value::text(std::move(first)), auth::Value::text(std::move(second))});
            return StageResult::success({});
        };
        for (const auto& [method, reward, type_argument] : std::array<std::tuple<std::string_view, std::string_view, bool>, 3>{{
                {"Lock_Tech", "LOCK_TECH", true}, {"Unlock_Tech", "UNLOCK_TECH", true}, {"Set_Tech_Level", "SET_TECH_LEVEL", false}}}) {
            if (auto added = scheduler.value().register_method(script::foc::handle_player, std::string(method),
                [stage, method, reward, type_argument](auth::BindingContext& context, const auth::ValueList& arguments) {
                    return stage(context, arguments, method, std::string(reward), type_argument);
                }); !added) return Result::failure(added.error());
        }
    }
    if (auto added = scheduler.value().register_method(script::foc::handle_player, "Get_Difficulty",
        [difficulties = std::move(difficulties)](auth::BindingContext&, const auth::ValueList& arguments) {
            using DifficultyResult = core::Result<auth::ValueList>;
            const auto* self = arguments.empty() ? nullptr : std::get_if<auth::Handle>(&arguments.front().data);
            if (!self || self->kind != script::foc::handle_player || !difficulties.contains(self->id))
                return DifficultyResult::failure(problem("Get_Difficulty requires a registered player"));
            return DifficultyResult::success({auth::Value::text(difficulties.at(self->id))});
        }); !added) return Result::failure(added.error());
    if (auto added = register_story_world_reads(scheduler.value(), players, reader); !added) return Result::failure(added.error());
    if (auto added = register_player_stances(scheduler.value(), reader); !added) return Result::failure(added.error());
    if (auto added = register_particle_attach(scheduler.value(), players, true); !added) return Result::failure(added.error());
    // GOL-11: Find_All_Objects_Of_Type for the story scripts. The same filter and original-type identity match as the object
    // scripts' query (parse_galactic_object_filter / matches_galactic_object_filter), over the completed world's actors in
    // newest first (RGC-113), like Find_First_Object; births the same story step staged show after the step publishes.
    if (players.object_query_catalog) {
        if (auto added = scheduler.value().register_binding("Find_All_Objects_Of_Type",
                [catalog = players.object_query_catalog, reader](auth::BindingContext& context, const auth::ValueList& arguments) -> core::Result<auth::ValueList> {
            using Values = core::Result<auth::ValueList>;
            auto filter = parse_galactic_object_filter(arguments, *catalog);
            if (!filter) return script_error_exit(context, filter.error().message); // RS-01, L-61
            auto staged = context.query_immediate("galactic.object_find_all", arguments); // SSU-06: with this step's spawns
            if (staged || staged.error().code != auth::codes::missing_api) return staged;
            const auto snapshot = reader ? reader() : nullptr;
            if (!snapshot) return Values::failure(problem("Find_All_Objects_Of_Type: the galaxy is not available"));
            const auto records = snapshot->actor_records();
            context.charge_host_work(records.size() * auth::host_record_visit_units); // the unit the object scripts' query charges
            std::vector<sim::EntityId> matched;
            for (const auto& actor : records) {
                const auto type = catalog->types.find(actor.current_type);
                auto match = matches_galactic_object_filter(filter.value(), actor, type == catalog->types.end() ? nullptr : &type->second);
                if (!match) return Values::failure(match.error());
                if (match.value()) matched.push_back(actor.id);
            }
            std::sort(matched.begin(), matched.end(), std::greater<>{}); // the records' own order is not promised; only the matches are sorted
            auth::ValueList found;
            found.reserve(matched.size());
            for (const auto id : matched) found.push_back(auth::Value{auth::Handle{script::foc::handle_game_object, id}});
            return Values::success({auth::Value{std::move(found)}});
        }); !added) return Result::failure(added.error());
    }
    if (auto added = register_player_valid(scheduler.value(), players); !added) return Result::failure(added.error());
    // A type wrapper is valid while it names a type; the stock SpawnList tests each one before it spawns it.
    if (auto added = scheduler.value().register_method(script::foc::handle_type, "Is_Valid",
        [](auth::BindingContext&, const auth::ValueList& arguments) {
            using TypeValid = core::Result<auth::ValueList>;
            const auto* type = arguments.size() == 1 ? std::get_if<auth::Handle>(&arguments.front().data) : nullptr;
            return TypeValid::success({auth::Value{type && type->kind == script::foc::handle_type && type->id != 0}});
        }); !added) return Result::failure(added.error());
    if (auto added = auth::register_galactic_first_object(scheduler.value(), players.types, players.planets,
        std::move(reader)); !added) return Result::failure(added.error());
    std::set<std::uint64_t> advisor_players;
    for (const auto& player : players.players) advisor_players.insert(player.id);
    const auto tutorial_players = advisor_players;
    if (auto added = scheduler.value().register_method(script::foc::handle_player, "Enable_Advisor_Hints",
        [advisor_players = std::move(advisor_players)](auth::BindingContext& context, const auth::ValueList& arguments) {
            using HintsResult = core::Result<auth::ValueList>;
            const auto* self = arguments.empty() ? nullptr : std::get_if<auth::Handle>(&arguments.front().data);
            if (arguments.size() != 3 || !self || self->kind != script::foc::handle_player
                || !advisor_players.contains(self->id) || !std::get_if<std::string>(&arguments[1].data)
                || !std::get_if<bool>(&arguments[2].data))
                return HintsResult::failure(problem("Enable_Advisor_Hints requires a registered player, mode string and boolean"));
            // WGUI-104: the player's enabled flag of that mode alone; no deadline or index moves. Presentation only, so it is
            // published for that player's HUD. The modes are those Get_Game_Mode names (L-51); what the original does with
            // another name is not read, so it is reported and changes nothing.
            const auto& mode = std::get<std::string>(arguments[1].data);
            if (mode != "Galactic" && mode != "Land" && mode != "Space")
                context.report(auth::codes::unsupported_api, "Enable_Advisor_Hints: unknown game mode " + mode + "; story script continues");
            else context.issue_presentation(std::string(verb_advisor_hints), {arguments[0], arguments[1], arguments[2]});
            return HintsResult::success({});
        }); !added) return Result::failure(added.error());
    // WST-130: retail stores the boolean as the player's black-market or sabotage tutorial flag and returns nothing. The
    // market takes its tutorial prices from the campaign's Tutorial tag instead (WGEP-103), which the stock tutorial pairs
    // with this call at its start; the per-player flag is not held.
    for (const std::string_view method : {"Set_Black_Market_Tutorial", "Set_Sabotage_Tutorial"})
        if (auto added = scheduler.value().register_method(script::foc::handle_player, std::string(method),
            [players = tutorial_players, method](auth::BindingContext& context, const auth::ValueList& arguments) {
                using FlagResult = core::Result<auth::ValueList>;
                const auto* self = arguments.empty() ? nullptr : std::get_if<auth::Handle>(&arguments.front().data);
                if (!self || self->kind != script::foc::handle_player || !players.contains(self->id))
                    return FlagResult::failure(problem(std::string(method) + " requires a registered player"));
                if (arguments.size() < 2) return FlagResult::failure(problem(std::string(method) + " -- Missing required parameter."));
                if (!std::get_if<bool>(&arguments[1].data))
                    return FlagResult::failure(problem(std::string(method) + " -- invalid type for parameter 1.  Expected boolean."));
                context.report(auth::codes::unsupported_api,
                    std::string(method) + ": the per-player tutorial flag is not held; story script continues");
                return FlagResult::success({});
            }); !added) return Result::failure(added.error());
    if (auto added = scheduler.value().register_prelude(player_module); !added) return Result::failure(added.error());
    std::map<std::string, sim::galactic::PlanetId> planets;
    for (const auto& [name, id] : players.planets) {
        const auto key = lower(name);
        const auto found = planets.find(key);
        if (found == planets.end() || id > found->second) planets.insert_or_assign(key, id); // RGC-113: the newest
    }
    if (auto added = scheduler.value().register_binding("FindPlanet", [planets = std::move(planets)](
            auth::BindingContext& context, const auth::ValueList& arguments) {
        using Lookup = core::Result<auth::ValueList>;
        if (arguments.empty() || !std::holds_alternative<std::string>(arguments.front().data)) {
            context.report(auth::codes::invalid_request, "FindPlanet requires a string first argument");
            context.request_exit();
            return Lookup::success({});
        }
        const auto found = planets.find(lower(std::get<std::string>(arguments.front().data)));
        if (found == planets.end()) return Lookup::success({});
        return Lookup::success({auth::Value{auth::Handle{script::foc::handle_game_object, found->second}}});
    }); !added) return Result::failure(added.error());
    // RGC-176..178: type lookup, creation and the AI hand-off. Creation and the free-store write run in the ordered
    // native shadow of the story phase (the same journaled creation as the AI's forced production), so identities,
    // streams and the replay journal are the session's own on every peer and worker count.
    std::map<std::string, sim::galactic::TypeId> type_names;
    for (const auto& [name, id] : players.types) {
        const auto key = lower(name);
        const auto found = type_names.find(key);
        if (found == type_names.end() || id < found->second) type_names.insert_or_assign(key, id);
    }
    for (const auto& [planet, row] : players.planet_types) {
        static_cast<void>(planet);
        type_names.try_emplace(lower(row.first), row.second);
    }
    if (auto added = scheduler.value().register_binding("Find_Object_Type", [type_names = std::move(type_names)](
            auth::BindingContext& context, const auth::ValueList& arguments) {
        using Lookup = core::Result<auth::ValueList>;
        if (arguments.empty() || !std::holds_alternative<std::string>(arguments.front().data)) {
            context.report(auth::codes::invalid_request, "Find_Object_Type requires a string first argument");
            context.request_exit();
            return Lookup::success({});
        }
        const auto found = type_names.find(lower(std::get<std::string>(arguments.front().data)));
        if (found == type_names.end()) return Lookup::success({});
        return Lookup::success({auth::Value{auth::Handle{script::foc::handle_type, found->second}}});
    }); !added) return Result::failure(added.error());
    std::set<std::uint64_t> spawn_players, spawn_planets;
    for (const auto& player : players.players) spawn_players.insert(player.id);
    for (const auto& planet : players.planets) spawn_planets.insert(planet.second);
    // The names a refused creation is reported by.
    std::map<std::uint64_t, std::string> spawn_type_names, spawn_planet_names;
    for (const auto* list : {&players.types, &players.unplaced_types})
        for (const auto& [name, id] : *list) spawn_type_names.try_emplace(id, name);
    for (const auto& [name, id] : players.planets) spawn_planet_names.try_emplace(id, name);
    if (auto added = scheduler.value().register_binding("Spawn_Unit", [spawn_players = std::move(spawn_players), spawn_planets = std::move(spawn_planets),
            spawn_type_names = std::move(spawn_type_names), spawn_planet_names = std::move(spawn_planet_names)](
            auth::BindingContext& context, const auth::ValueList& arguments) {
        using Spawn = core::Result<auth::ValueList>;
        const auto refuse = [&](std::string message) {
            context.report(auth::codes::invalid_request, std::move(message));
            context.request_exit();
            return Spawn::success({});
        };
        // RGC-176: three arguments (extra ones are ignored), each checked in order; nothing is created on a refusal.
        if (arguments.size() < 3) return refuse("Spawn_Unit requires a type, a planet and a player");
        const auto* type = std::get_if<auth::Handle>(&arguments[0].data);
        if (!type || type->kind != script::foc::handle_type || !type->id) return refuse("Spawn_Unit: parameter 1 is not an object type");
        const auto* planet = std::get_if<auth::Handle>(&arguments[1].data);
        if (!planet || planet->kind != script::foc::handle_game_object || !spawn_planets.contains(planet->id))
            return refuse("Spawn_Unit: parameter 2 is not a planet");
        const auto* player = std::get_if<auth::Handle>(&arguments[2].data);
        if (!player || player->kind != script::foc::handle_player || !spawn_players.contains(player->id))
            return refuse("Spawn_Unit: parameter 3 is not a player");
        auto made = context.apply_immediate("galactic.spawn_unit", {arguments[2], arguments[1], arguments[0]});
        const auto named = [](const auto& names, const std::uint64_t id) {
            const auto found = names.find(id);
            return found == names.end() ? "#" + std::to_string(id) : found->second;
        };
        if (!made) {
            auto error = made.error();
            error.message += " (Spawn_Unit of " + named(spawn_type_names, type->id) + " at " + named(spawn_planet_names, planet->id) + ")";
            return Spawn::failure(std::move(error));
        }
        if (made.value().empty()) {
            // RGC-178: a null creation is a script warning and no table.
            context.report(auth::codes::script_warning, "Spawn_Unit: the type created no object: " + named(spawn_type_names, type->id)
                + " at " + named(spawn_planet_names, planet->id));
            return Spawn::success({});
        }
        return made;
    }); !added) return Result::failure(added.error());
    if (auto added = scheduler.value().register_method(script::foc::handle_game_object, "Prevent_AI_Usage",
        [](auth::BindingContext& context, const auth::ValueList& arguments) {
            using Prevent = core::Result<auth::ValueList>;
            const auto* actor = arguments.size() == 2 ? std::get_if<auth::Handle>(&arguments[0].data) : nullptr;
            const auto* flag = arguments.size() == 2 ? std::get_if<bool>(&arguments[1].data) : nullptr;
            if (!actor || actor->kind != script::foc::handle_game_object || !flag)
                return Prevent::failure(problem("Prevent_AI_Usage requires an object and a Boolean"));
            auto applied = context.apply_immediate("galactic.story_prevent_ai_usage", arguments);
            if (!applied) return applied;
            const auto* done = !applied.value().empty() && applied.value().size() <= 2 ? std::get_if<bool>(&applied.value()[0].data) : nullptr;
            if (!done) return Prevent::failure(problem("Prevent_AI_Usage native result is invalid"));
            if (!*done) context.report(auth::codes::script_warning, prevent_ai_usage_warning(applied.value()));
            return Prevent::success({});
        }); !added) return Result::failure(added.error());
    // #7132: Player.Give_Money and a game object's Despawn, through the same ordered immediate effects as Spawn_Unit and Prevent_AI_Usage
    // (the object-script host binds both the same way). Arguments are checked before anything is asked of the world.
    if (auto added = scheduler.value().register_method(script::foc::handle_player, "Give_Money",
        [](auth::BindingContext& context, const auth::ValueList& arguments) {
            using Cash = core::Result<auth::ValueList>;
            const auto* player = arguments.size() == 2 ? std::get_if<auth::Handle>(&arguments[0].data) : nullptr;
            const auto* amount = arguments.size() == 2 ? std::get_if<script::numeric::LuaNumber>(&arguments[1].data) : nullptr;
            if (!player || player->kind != script::foc::handle_player || !amount) return Cash::failure(problem("Give_Money requires a player and numeric amount"));
            auto result = context.apply_immediate("galactic.give_money", arguments);
            if (!result) return result;
            return Cash::success({});
        }); !added) return Result::failure(added.error());
    if (auto added = scheduler.value().register_method(script::foc::handle_game_object, "Despawn",
        [](auth::BindingContext& context, const auth::ValueList& arguments) {
            using Gone = core::Result<auth::ValueList>;
            const auto* object = arguments.size() == 1 ? std::get_if<auth::Handle>(&arguments[0].data) : nullptr;
            if (!object || object->kind != script::foc::handle_game_object) return Gone::failure(problem("Despawn requires an object"));
            auto result = context.apply_immediate("galactic.object_despawn", arguments);
            if (!result) return result;
            return Gone::success({});
        }); !added) return Result::failure(added.error());
    // WST-56: the sub-plot scripts edit their plots (Lock_List/Unlock_List set the reward parameter, then send the event).
    {
        std::vector<core::Diagnostic> errors;
        script::foc::detail::register_story_plot_bindings(scheduler.value(),
            script::foc::StoryPlotAccess([link] { return link->impl().plots.link.get(); }), errors, story_token_names(players));
        if (!errors.empty()) return Result::failure(errors.front());
    }
    // WST-37/55: Story_Event(name[, object]) stages a STORY_AI_NOTIFICATION broadcast. The debug build's
    // The debug build dispatches the notification to the sub-plots at the call (WST-55), so the engine commits it at the call's place in
    // the script's command order, after the Set_Reward_Parameter calls before it (their values are captured per trigger).
    {
        std::map<std::uint64_t, std::string> names;
        for (const auto& [name, id] : players.planets) names.try_emplace(id, upper_text(name));
        if (auto added = scheduler.value().register_binding("Story_Event", [names = std::move(names)](
                auth::BindingContext& context, const auth::ValueList& arguments) {
            using Sent = core::Result<auth::ValueList>;
            if (arguments.empty() || arguments.size() > 2 || !std::holds_alternative<std::string>(arguments[0].data))
                return Sent::failure(problem("Story_Event expects a name and an optional object"));
            std::string planet;
            bool has_object = false;
            if (arguments.size() == 2 && !std::holds_alternative<std::monostate>(arguments[1].data)) {
                const auto* object = std::get_if<auth::Handle>(&arguments[1].data);
                if (!object || object->kind != script::foc::handle_game_object)
                    return Sent::failure(problem("Story_Event: the second argument must be a game object"));
                has_object = true;
                if (const auto found = names.find(object->id); found != names.end()) planet = found->second;
            }
            context.issue_command(std::string(verb_story_event), {auth::Value::text(std::get<std::string>(arguments[0].data)),
                auth::Value::text(has_object ? "1" : "0"), auth::Value::text(planet)});
            return Sent::success({});
        }); !added) return Result::failure(added.error());
    }
    // Check_Story_Flag(player, name[, planet[, reset]]): whether a TRIGGER_AI reward set (player, planet, name); `reset`
    // clears it. The read sees the flags as of the end of the last story step; the clear is committed in command order
    // after the service, so a flag consumed by one script is gone for every later service.
    if (auto added = scheduler.value().register_binding("Check_Story_Flag", [link](
            auth::BindingContext& context, const auth::ValueList& arguments) {
        using Checked = core::Result<auth::ValueList>;
        if (arguments.size() < 2 || arguments.size() > 4 || !std::holds_alternative<std::string>(arguments[1].data))
            return Checked::failure(problem("Check_Story_Flag expects a player, a flag name, an optional planet and an optional reset"));
        const auto* player = std::get_if<auth::Handle>(&arguments[0].data);
        if (!player && !std::holds_alternative<std::monostate>(arguments[0].data))
            return Checked::failure(problem("Check_Story_Flag: the first argument must be a player"));
        std::uint64_t planet = 0;
        if (arguments.size() > 2 && !std::holds_alternative<std::monostate>(arguments[2].data)) {
            const auto* object = std::get_if<auth::Handle>(&arguments[2].data);
            if (!object || object->kind != script::foc::handle_game_object)
                return Checked::failure(problem("Check_Story_Flag: the planet must be a game object or nil"));
            planet = object->id;
        }
        bool reset = false;
        if (arguments.size() > 3 && !std::holds_alternative<std::monostate>(arguments[3].data)) {
            const auto* flag = std::get_if<bool>(&arguments[3].data);
            if (!flag) return Checked::failure(problem("Check_Story_Flag: reset must be a Boolean or nil"));
            reset = *flag;
        }
        // No such player (a faction that is not in this game): nothing can have set a flag for it.
        if (!player || player->kind != script::foc::handle_player) return Checked::success({auth::Value{false}});
        const auto& name = std::get<std::string>(arguments[1].data);
        const auto* sink = link->impl().sink.get();
        const bool set = sink && sink->flag(static_cast<story::Player>(player->id), planet, name);
        if (set && reset)
            context.issue_command(std::string(verb_story_flag_clear), {auth::Value::text(std::to_string(player->id)),
                auth::Value::text(std::to_string(planet)), auth::Value::text(name)});
        return Checked::success({auth::Value{set}});
    }); !added) return Result::failure(added.error());
    // Letter_Box_In(seconds) / Letter_Box_Out(seconds) (legacy #6634): the cinematic bands slide in or out over `seconds`
    // (0 = at once; stock scripts pass 0 and 2). Staged like Story_Event and committed in the service's command order, where
    // the session makes a local presentation request for the plot owner's seat: nothing here reaches the simulation. A call
    // without exactly one finite, non-negative number is a named script fault for that thread, never a match abort.
    for (const auto& [name, direction] : std::array<std::pair<std::string_view, std::string_view>, 2>{{{"Letter_Box_In", "in"}, {"Letter_Box_Out", "out"}}}) {
        if (auto added = scheduler.value().register_binding(std::string(name),
                auth::letter_box_binding(std::string(name), std::string(direction), std::string(verb_letter_box))); !added)
            return Result::failure(added.error());
    }
    // Stop_All_Music() (OPC-22) and Resume_Mode_Based_Music() (OPC-23): the one music player stops or goes back to the mode's
    // ambient music, for every human player. Staged like Letter_Box_In; nothing here reaches the simulation. Arguments are a
    // warning that stages nothing (OPC-02).
    for (const auto& [name, verb] : std::array<std::pair<std::string_view, std::string_view>, 2>{{
             {"Stop_All_Music", verb_stop_all_music}, {"Resume_Mode_Based_Music", verb_resume_mode_music}}}) {
        if (auto added = scheduler.value().register_binding(std::string(name), [name, verb](auth::BindingContext& context,
                const auth::ValueList& arguments) -> core::Result<auth::ValueList> {
                if (!arguments.empty())
                    context.report(auth::codes::script_warning, std::string(name) + " takes no parameters; the call is ignored.");
                else context.issue_command(std::string(verb), {});
                return core::Result<auth::ValueList>::success({});
            }); !added) return Result::failure(added.error());
    }
    constexpr std::array<std::string_view, 5> gui_calls{"GUI_Component_Visibility", "GUI_Component_Enable", "GUI_Component_Text",
        "GUI_Button_Icon", "GUI_Component_Stop_Flash"};
    // A host without a sealed registry has no linked component, which is the retail state with no command bar: every call
    // finds no component, a script error that ends its script after the thread's pass (docs/behaviour/story-gui-calls.md, SGC-02).
    const std::shared_ptr<const StoryGuiLookup> gui_lookup = players.gui_lookup ? players.gui_lookup : std::make_shared<const StoryGuiRegistry>(std::vector<std::string>{});
    for (const auto name : gui_calls) {
        if (auto added = scheduler.value().register_binding(std::string(name), [name, lookup = gui_lookup](
                auth::BindingContext& context, const auth::ValueList& arguments) -> core::Result<auth::ValueList> {
            auto checked = parse_story_gui_request(name, arguments, *lookup);
            if (!checked) return script_error_exit(context, checked.error().message);
            const auto& gui = checked.value();
            auth::ValueList request{auth::Value::text(std::string(name)), auth::Value::text(gui.component)};
            if (gui.kind == StoryGuiRequest::Kind::visibility || gui.kind == StoryGuiRequest::Kind::enable)
                request.push_back(auth::Value{gui.flag});
            else if (gui.kind != StoryGuiRequest::Kind::stop_flash) {
                request.push_back(auth::Value::text(gui.value));
                if (gui.kind == StoryGuiRequest::Kind::icon)
                    for (const auto channel : gui.color) request.push_back(auth::Value::number(channel));
            }
            context.issue_presentation_coalesced(std::string(verb_story_gui), std::move(request), story_gui_coalesce_key(name, gui.component));
            return core::Result<auth::ValueList>::success({});
        }); !added) return Result::failure(added.error());
    }
    // Debug sinks (PGDebug, NEW-L22, GOL-20): no file is written; `ScriptError`'s message is reported as a diagnostic.
    if (auto added = register_debug_sinks(scheduler.value()); !added) return Result::failure(added.error());
    register_story_tray_bindings(scheduler.value(), players); // docs/ui/tray-lua-api.md

    std::vector<std::string_view> implemented{"GlobalValue.Get", "GlobalValue.Set", "Game_Message", "Get_Game_Mode", "Find_First_Object", "Find_Object_Type", "Spawn_Unit", "FindPlanet", "FindPlanet.Get_All_Planets", "FindTarget.Reachable_Target", "Find_Path", "EvaluatePerception", "Assemble_Fleet", "Find_Player", "DiscreteDistribution.Create", "GameRandom", "GameRandom.Get_Float", "_OuputDebug", "_ScriptMessage",
        "_CustomScriptMessage", "_MessagePopup", "DumpCallStack", "Get_Story_Plot", "Story_Event", "Check_Story_Flag", "Letter_Box_In", "Letter_Box_Out", "Stop_All_Music", "Resume_Mode_Based_Music",
        "GUI_Component_Visibility", "GUI_Component_Enable", "GUI_Component_Text", "GUI_Button_Icon", "GUI_Component_Stop_Flash", "Script.Debug_Should_Issue_Event_Alert"};
    if (players.object_query_catalog) implemented.push_back("Find_All_Objects_Of_Type");
    if (weighted_lists) implemented.push_back("WeightedTypeList.Create");
    // `Object`, `Target`, `Budget`, `FreeStore` and `PlayerObject` are variables of the scripts (Common_Base_Definitions
    // clears them), and the inventory's "Object.x" names are methods of the wrappers they hold; bound as global tables they
    // would be protected and fault every Base_Definitions. Calls on them fail as an index of nil until the wrappers exist.
    for (const std::string_view name : auth::missing_galactic_api_names()) {
        const std::string_view receiver = name.substr(0, name.find('.'));
        if (receiver != name && (receiver == "Object" || receiver == "Target" || receiver == "Budget" || receiver == "FreeStore" || receiver == "PlayerObject")) implemented.push_back(name);
    }
    if (auto missing = auth::register_missing_galactic_api(scheduler.value(), implemented); !missing) return Result::failure(missing.error());
    return scheduler;
}

core::Result<void> start_galactic_story_scripts(auth::ScriptScheduler& scripts, const GalacticStoryScripts& content,
    std::vector<std::string>& notes, const std::string& campaign_name) {
    for (const auto& line : content.scoring_notes()) notes.push_back(line);
    // FS-44: definitions precede creation of main; mode start runs before its first pump.
    if (const auto instance = content.scoring_instance(); instance != 0) {
        if (auto created = scripts.create_instance(instance, content.scoring_module()); !created) {
            notes.push_back("scoring script: " + content.scoring_module() + " did not start: " + created.error().code + " " + created.error().message);
        } else {
            const std::uint64_t tick = scripts.completed_tick() + 1;
            for (std::uint64_t step = 0; step < 3; ++step) {
                if (step == 2 && campaign_name.empty()) continue;
                auth::ScriptEvent event;
                event.key = {tick, auth::first_simulation_producer, instance, step};
                event.target = instance;
                event.kind = step == 1 ? auth::ScriptEvent::Kind::start_thread : auth::ScriptEvent::Kind::call;
                event.name = step == 0 ? "Base_Definitions" : step == 1 ? "main" : "Game_Mode_Starting_Event";
                if (step == 2) event.arguments = {auth::Value::text("Galactic"), auth::Value::text(upper_text(campaign_name))};
                if (auto posted = scripts.submit_event(std::move(event)); !posted) return posted;
            }
        }
    }
    for (const auto& entry : content.entries()) {
        if (entry.module.empty()) continue;
        if (auto created = scripts.create_instance(entry.instance, entry.module); !created) {
            // A chunk that fails to load leaves no instance (create_instance): the campaign goes on without it.
            notes.push_back(entry.subplot + ": Lua_Script " + entry.script + " did not start: " + created.error().code + " " + created.error().message);
            continue;
        }
        const std::uint64_t tick = scripts.completed_tick() + 1;
        // The initialization events the engine gives a fresh script before its first pump (L-20, L-27, WST-53).
        for (std::uint64_t step = 0; step < 2; ++step) {
            auth::ScriptEvent event;
            event.key = {tick, auth::first_simulation_producer, entry.instance, step};
            event.target = entry.instance;
            event.kind = step == 0 ? auth::ScriptEvent::Kind::call : auth::ScriptEvent::Kind::start_thread;
            event.name = step == 0 ? "Base_Definitions" : "main";
            if (auto posted = scripts.submit_event(std::move(event)); !posted) return posted;
        }
    }
    return core::Result<void>::success();
}

core::Result<void> submit_galactic_scoring_call(auth::ScriptScheduler& scripts, const GalacticStoryScripts& content,
    std::string event, auth::ValueList arguments, std::uint64_t& sequence, const std::span<const ScoringCallFact> facts) {
    const auto instance = content.scoring_instance();
    if (instance == 0) return core::Result<void>::success();
    const auto running = scripts.instances();
    if (!std::binary_search(running.begin(), running.end(), instance)) return core::Result<void>::success();
    auth::ScriptEvent posted;
    posted.key = {scripts.completed_tick() + 1, auth::galactic_story_call_producer, instance, ++sequence};
    posted.target = instance;
    posted.kind = auth::ScriptEvent::Kind::call;
    posted.name = std::move(event);
    posted.arguments = std::move(arguments);
    if (!facts.empty()) posted.parameter = scoring_call_facts(facts);
    return scripts.submit_event(std::move(posted));
}

core::Result<void> forward_galactic_story_calls(auth::ScriptScheduler& scripts, const GalacticStoryScripts& content,
    std::span<const story::SubPlotDef> definitions, std::span<const story::ScriptCall> calls, std::uint64_t& sequence) {
    if (calls.empty()) return core::Result<void>::success();
    const auto running = scripts.instances();
    for (const auto& call : calls) {
        if (call.subplot >= definitions.size()) return core::Result<void>::failure(problem("story call names a sub-plot outside the plot table"));
        const auto* entry = content.find(definitions[call.subplot].name);
        if (entry == nullptr || !std::binary_search(running.begin(), running.end(), entry->instance)) continue;
        auth::ScriptEvent event;
        event.key = {scripts.completed_tick() + 1, auth::galactic_story_call_producer, entry->instance, ++sequence};
        event.target = entry->instance;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = "Story_Event_Trigger";
        event.arguments.push_back(auth::Value::text(call.event));
        if (auto posted = scripts.submit_event(std::move(event)); !posted) return posted;
    }
    return core::Result<void>::success();
}

} // namespace eawr::campaign
