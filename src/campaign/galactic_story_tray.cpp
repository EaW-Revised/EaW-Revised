#include "story_tray.hpp"

#include "eawr/script/authoritative/galactic_bridge.hpp"
#include "eawr/script/authoritative/tray_api.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/galactic/commands.hpp"

#include <algorithm>
#include <charconv>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>

namespace eawr::campaign {
namespace {

namespace auth = script::authoritative;
namespace story = sim::galactic::story;
using Values = core::Result<auth::ValueList>;

std::string upper_name(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}

// What the two functions check their arguments against: the campaign's players and every type name the story host knows.
struct TrayVocabulary {
    std::set<std::uint64_t> players;
    std::set<std::string> types;                      // upper-case
    std::map<std::uint64_t, std::string> type_names;  // by the identity a type handle carries
    auth::TrayNotes notes;
};

// The player argument; null (and a note) when it is no player of this campaign.
const auth::Handle* tray_player(auth::BindingContext& context, TrayVocabulary& vocabulary, const auth::Value& value,
    const std::string& call) {
    const auto* player = std::get_if<auth::Handle>(&value.data);
    if (player && player->kind == script::foc::handle_player && vocabulary.players.contains(player->id)) return player;
    vocabulary.notes.say(context, call + ": the first argument must be a player; the call does nothing");
    return nullptr;
}

// The optional seat argument: 0 for every seat of the player, empty (and a note) when it is not a seat number.
std::optional<std::uint32_t> tray_seat(auth::BindingContext& context, TrayVocabulary& vocabulary, const auth::ValueList& args,
    std::size_t at, const std::string& call) {
    if (args.size() <= at || std::holds_alternative<std::monostate>(args[at].data)) return 0U;
    if (const auto* number = std::get_if<script::numeric::LuaNumber>(&args[at].data)) {
        const auto whole = static_cast<std::int32_t>(*number);
        if (whole > 0 && script::numeric::LuaNumber(whole).repr == number->repr) return static_cast<std::uint32_t>(whole);
    }
    vocabulary.notes.say(context, call + ": the seat must be a seat number or nil; the call does nothing");
    return std::nullopt;
}

void stage(auth::BindingContext& context, std::string_view request, std::uint64_t player, std::uint32_t seat,
    std::vector<std::string> parameters) {
    auth::ValueList arguments{auth::Value::text(std::string(request)), auth::Value::text(std::to_string(player)),
        auth::Value::text(std::to_string(seat))};
    for (auto& parameter : parameters) arguments.push_back(auth::Value::text(std::move(parameter)));
    context.issue_presentation(std::string(verb_story_tray), std::move(arguments));
}

// EawrTray.Hide_Types(player, {type names or types} [, seat]): replaces the hidden list; {} or nil clears it.
Values hide_types(auth::BindingContext& context, const auth::ValueList& args, TrayVocabulary& vocabulary) {
    const std::string call(auth::tray_hide_binding);
    const auto done = [] { return Values::success({}); };
    if (args.size() < 2 || args.size() > 3) {
        vocabulary.notes.say(context, call + " takes a player, a list of types and an optional seat; the call does nothing");
        return done();
    }
    const auto* player = tray_player(context, vocabulary, args[0], call);
    if (!player) return done();
    const auto* list = std::get_if<std::vector<auth::Value>>(&args[1].data);
    if (!list && !std::holds_alternative<std::monostate>(args[1].data)) {
        vocabulary.notes.say(context, call + ": the second argument must be a list of types or nil; the call does nothing");
        return done();
    }
    const auto seat = tray_seat(context, vocabulary, args, 2, call);
    if (!seat) return done();
    std::vector<std::string> names;
    if (list) for (const auto& entry : *list) {
        if (const auto* text = std::get_if<std::string>(&entry.data)) {
            auto name = upper_name(*text);
            if (vocabulary.types.contains(name)) names.push_back(std::move(name));
            else vocabulary.notes.say(context, call + ": unknown type " + *text + " is ignored");
            continue;
        }
        const auto* type = std::get_if<auth::Handle>(&entry.data);
        const auto found = type && type->kind == script::foc::handle_type ? vocabulary.type_names.find(type->id)
                                                                          : vocabulary.type_names.end();
        if (found != vocabulary.type_names.end()) names.push_back(found->second);
        else vocabulary.notes.say(context, call + ": a list entry that is no type name and no type is ignored");
    }
    stage(context, story::tray_hide_request, player->id, *seat, std::move(names));
    return done();
}

// EawrTray.Set_Selected(player, component, true/false [, seat]): lights or unlights a command-bar control.
Values set_selected(auth::BindingContext& context, const auth::ValueList& args, TrayVocabulary& vocabulary) {
    const std::string call(auth::tray_selected_binding);
    const auto done = [] { return Values::success({}); };
    if (args.size() < 3 || args.size() > 4) {
        vocabulary.notes.say(context, call + " takes a player, a control name, true or false and an optional seat; the call does nothing");
        return done();
    }
    const auto* player = tray_player(context, vocabulary, args[0], call);
    if (!player) return done();
    const auto* component = std::get_if<std::string>(&args[1].data);
    const auto* selected = std::get_if<bool>(&args[2].data);
    if (!component || component->empty() || component->size() > sim::galactic::max_gui_component_name || !selected) {
        vocabulary.notes.say(context, call + ": needs a control name and true or false; the call does nothing");
        return done();
    }
    const auto seat = tray_seat(context, vocabulary, args, 3, call);
    if (!seat) return done();
    // Whether the HUD has a control of that name is the player's screen's business: it names an unknown one itself.
    stage(context, story::tray_selected_request, player->id, *seat, {*component, *selected ? "1" : "0"});
    return done();
}

std::uint64_t number_of(std::string_view text) {
    std::uint64_t value{};
    const auto [stop, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && stop == text.data() + text.size() ? value : 0;
}

} // namespace

void register_story_tray_bindings(auth::ScriptScheduler& scheduler, const GalacticStoryPlayers& players) {
    const auto vocabulary = std::make_shared<TrayVocabulary>();
    for (const auto& player : players.players) vocabulary->players.insert(player.id);
    for (const auto* rows : {&players.types, &players.unplaced_types})
        for (const auto& [name, id] : *rows) {
            auto key = upper_name(name);
            vocabulary->type_names.try_emplace(id, key);
            vocabulary->types.insert(std::move(key));
        }
    for (const auto& [planet, row] : players.planet_types) {
        static_cast<void>(planet);
        auto key = upper_name(row.first);
        vocabulary->type_names.try_emplace(row.second, key);
        vocabulary->types.insert(std::move(key));
    }
    scheduler.replace_stub_binding(auth::tray_hide_binding, [vocabulary](auth::BindingContext& context, const auth::ValueList& args) {
        return hide_types(context, args, *vocabulary);
    });
    scheduler.replace_stub_binding(auth::tray_selected_binding, [vocabulary](auth::BindingContext& context, const auth::ValueList& args) {
        return set_selected(context, args, *vocabulary);
    });
}

void publish_story_tray_requests(std::span<const auth::ScriptCommand> presentation, std::vector<story::PresentationEvent>& out) {
    for (const auto& command : presentation) {
        if (command.verb != verb_story_tray || command.arguments.size() < 3) continue;
        std::vector<std::string> text;
        for (const auto& argument : command.arguments)
            if (const auto* value = std::get_if<std::string>(&argument.data)) text.push_back(*value);
        if (text.size() != command.arguments.size()) continue;
        const auto owner = static_cast<story::Player>(number_of(text[1]));
        if (!owner) continue;
        auto request = std::move(text[0]);
        text.erase(text.begin(), text.begin() + 2);
        out.push_back({owner, story::ConsumerRequest{story::Consumer::tray, std::move(request), std::move(text)}});
    }
}

core::Result<void> forward_galactic_tray_call(auth::ScriptScheduler& scripts, const GalacticStoryScripts& content,
    std::span<const story::SubPlotDef> definitions, const sim::galactic::PlayerId player, const std::string_view callback,
    const auth::ValueList& arguments, std::uint64_t& sequence) {
    const auto running = scripts.instances();
    for (const auto& entry : content.entries()) {
        if (!std::binary_search(running.begin(), running.end(), entry.instance)) continue;
        // A script instance's number is its sub-plot's place in the plot table (GalacticStoryScripts::load).
        const auto at = entry.instance - first_story_script_instance - 1;
        if (at >= definitions.size() || definitions[at].name != entry.subplot
            || definitions[at].owner != static_cast<story::Player>(player)) continue;
        auth::ScriptEvent event;
        event.key = {scripts.completed_tick() + 1, auth::galactic_story_call_producer, entry.instance, ++sequence};
        event.target = entry.instance;
        event.kind = auth::ScriptEvent::Kind::call;
        event.name = std::string(callback);
        event.arguments = arguments;
        if (auto posted = scripts.submit_event(std::move(event)); !posted) return posted;
    }
    return core::Result<void>::success();
}

} // namespace eawr::campaign
