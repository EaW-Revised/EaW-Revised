#include "script_presentation.hpp"

#include "eawr/campaign/game_session.hpp"
#include "eawr/core/from_chars.hpp"
#include "eawr/platform/story_request.hpp"
#include "eawr/script/authoritative/letter_box.hpp"
#include "eawr/script/authoritative/story_presentation.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/math/fixed.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>

namespace eawr::platform::script_presentation {

namespace {

constexpr std::string_view point_camera_call = "Point_Camera_At";
constexpr std::string_view scroll_camera_call = "Scroll_Camera_To";
constexpr std::string_view remove_all_text_call = "Remove_All_Text";
constexpr std::string_view add_objective_call = "Add_Objective";

const std::string* call_name(const script::authoritative::ScriptCommand& command) {
    if (command.verb != script::foc::verb_presentation_call || command.arguments.empty()) return nullptr;
    return std::get_if<std::string>(&command.arguments[0].data);
}

// OPC-13 and OPC-20 words after the name: x, y, z as raw fixed-point integers, then the object ID or "-" (for a scroll, the
// object the camera follows on arrival).
std::optional<StoryRequest> point_camera(const script::authoritative::ScriptCommand& command) {
    const auto* name = call_name(command);
    if (name == nullptr || (*name != point_camera_call && *name != scroll_camera_call) || command.arguments.size() < 4)
        return std::nullopt;
    StoryRequest request;
    request.kind = *name == point_camera_call ? StoryRequestKind::point_camera : StoryRequestKind::scroll_camera;
    if (request.kind == StoryRequestKind::scroll_camera && command.arguments.size() == 5) {
        const auto* word = std::get_if<std::string>(&command.arguments[4].data);
        if (word != nullptr && *word != "-") {
            std::uint64_t id{};
            const auto parsed = std::from_chars(word->data(), word->data() + word->size(), id);
            if (parsed.ec != std::errc{} || parsed.ptr != word->data() + word->size()) return std::nullopt;
            request.object = id;
        }
    }
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const auto* word = std::get_if<std::string>(&command.arguments[axis + 1].data);
        std::int64_t raw{};
        if (word == nullptr) return std::nullopt;
        const auto parsed = std::from_chars(word->data(), word->data() + word->size(), raw);
        if (parsed.ec != std::errc{} || parsed.ptr != word->data() + word->size()) return std::nullopt;
        request.position[axis] = static_cast<double>(raw) / static_cast<double>(sim::math::Fixed::scale);
    }
    return request;
}

} // namespace

std::vector<LiveStoryRequest> story(std::span<const script::authoritative::ScriptCommand> commands, const std::uint64_t tick) {
    std::vector<LiveStoryRequest> made;
    for (const auto& command : commands) {
        if (script::authoritative::is_story_verb(command.verb) || command.verb == script::authoritative::verb_tactical_letter_box) {
            if (auto request = parse_story_command(command)) made.push_back({tick, std::move(*request)});
        } else if (auto request = point_camera(command)) {
            made.push_back({tick, std::move(*request)});
        }
    }
    return made;
}

std::vector<LiveStoryPresentationRequest> lock_controls(std::span<const script::authoritative::ScriptCommand> commands,
    const std::uint64_t tick) {
    std::vector<LiveStoryPresentationRequest> made;
    for (const auto& command : commands) {
        if (command.verb != script::foc::verb_lock_controls || command.arguments.size() != 1) continue;
        if (const auto* flag = std::get_if<bool>(&command.arguments[0].data))
            made.push_back({LiveStoryPresentationRequest::Kind::lock_controls, tick, *flag});
    }
    return made;
}

std::vector<LivePresentationCall> calls(std::span<const script::authoritative::ScriptCommand> commands, const std::uint64_t tick) {
    std::vector<LivePresentationCall> made;
    for (const auto& command : commands) {
        // OPC-23: Start_Cinematic_Camera, unless it is given false, puts the mode's ambient music back, in call order with the
        // script's music calls (the story request itself is story()'s).
        if (command.verb == script::authoritative::verb_story_camera && command.arguments.size() == 2) {
            const auto* action = std::get_if<std::string>(&command.arguments[0].data);
            const auto* music = std::get_if<std::string>(&command.arguments[1].data);
            if (action != nullptr && music != nullptr && *action == "start" && *music == "1")
                made.push_back({tick, "Resume_Mode_Based_Music", {}});
            continue;
        }
        if (command.verb != script::foc::verb_presentation_call || command.arguments.empty()) continue;
        if (const auto* name = call_name(command);
            name != nullptr && (*name == point_camera_call || *name == scroll_camera_call || *name == remove_all_text_call
                || *name == add_objective_call))
            continue; // a story request, or the story text's (story_battle)
        LivePresentationCall call;
        call.tick = tick;
        bool readable = true;
        for (std::size_t at = 0; at < command.arguments.size() && readable; ++at) {
            const auto* word = std::get_if<std::string>(&command.arguments[at].data);
            if (word == nullptr) { readable = false; break; }
            if (at == 0) call.name = *word; else call.arguments.push_back(*word);
        }
        if (readable) made.push_back(std::move(call));
    }
    return made;
}

std::vector<LiveStoryPresentationRequest> story_battle(std::span<const script::authoritative::ScriptCommand> commands,
    std::optional<sim::galactic::story::Goals>& goals, const std::uint64_t tick) {
    namespace st = sim::galactic::story;
    st::FakePresentationSink sink;
    for (const auto& command : commands) {
        // OPC-17: Remove_All_Text takes the screen text lines off in command order, between the text rewards around it.
        if (const auto* name = call_name(command); name != nullptr && *name == remove_all_text_call) {
            sink.receive({st::Player{}, st::ConsumerRequest{st::Consumer::text, std::string(remove_all_text_call), {}}});
            continue;
        }
        // OPC-26: a script's own objective joins the same list as the ADD_OBJECTIVE rewards; its flag files it as battle information.
        if (const auto* name = call_name(command); name != nullptr && *name == add_objective_call) {
            if (command.arguments.size() != 3) continue;
            const auto* text = std::get_if<std::string>(&command.arguments[1].data);
            const auto* information = std::get_if<std::string>(&command.arguments[2].data);
            if (text == nullptr || text->empty() || information == nullptr) continue;
            st::ObjectiveReward added;
            added.action = st::ObjectiveAction::add;
            added.objective.text_id = *text;
            added.objective.suggestion = *information == "1";
            if (!goals) goals.emplace(st::Player{});
            static_cast<void>(goals->apply(added, sink));
            continue;
        }
        if (command.verb != campaign::verb_story_presentation || command.arguments.empty()) continue;
        std::vector<std::string> words;
        for (const auto& argument : command.arguments) {
            const auto* word = std::get_if<std::string>(&argument.data);
            std::string text = word ? *word : std::string{};
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.erase(text.begin());
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
            words.push_back(std::move(text));
        }
        const auto& type = words.front();
        const auto param = [&words](const std::size_t slot) { return slot + 1 < words.size() ? words[slot + 1] : std::string{}; };
        // WST-48: the command-bar movie (the speaker's hologram): MULTIMEDIA's parameter 9 with its loop flag 10, COMMANDBAR_MOVIE's
        // parameter 1 with its flag 2 (a leading number, non-zero loops); STOP_COMMANDBAR_MOVIE ends it.
        const auto movie = [&](const std::size_t name, const std::size_t loop) {
            if (param(name).empty()) return;
            const bool looping = std::strtol(param(loop).c_str(), nullptr, 10) != 0;
            sink.receive({st::Player{}, st::ConsumerRequest{st::Consumer::movie, "COMMANDBAR_MOVIE", {param(name), looping ? "1" : "0"}}});
        };
        if (type == "STOP_COMMANDBAR_MOVIE") {
            sink.receive({st::Player{}, st::ConsumerRequest{st::Consumer::movie, "STOP_COMMANDBAR_MOVIE", {}}});
            continue;
        }
        if (type == "COMMANDBAR_MOVIE") { movie(0, 1); continue; }
        if (type == "MULTIMEDIA") {
            if (!param(0).empty()) {
                std::vector<std::string> text;
                for (std::size_t slot = 0; slot < 7; ++slot) text.push_back(param(slot));
                sink.receive({st::Player{}, st::ConsumerRequest{st::Consumer::text, "SCREEN_TEXT", std::move(text)}});
            }
            movie(8, 9);
            continue;
        }
        if (type == "ENABLE_OBJECTIVE_DISPLAY") { // as on the galaxy map: empty shows, integer zero hides, another integer shows
            st::ObjectiveReward reward;
            reward.action = st::ObjectiveAction::display;
            if (const auto text = param(0); !text.empty()) {
                std::int64_t value{};
                const auto* end = text.data() + text.size();
                const auto [stop, error] = std::from_chars(text.data() + (text.front() == '+' ? 1 : 0), end, value);
                if (error != std::errc{} || stop != end) continue;
                reward.visible = value != 0;
            }
            if (!goals) goals.emplace(st::Player{});
            static_cast<void>(goals->apply(reward, sink));
            continue;
        }
        if (param(0).empty()) continue;
        if (type == "SCREEN_TEXT") {
            std::vector<std::string> text;
            for (std::size_t slot = 0; slot < 7; ++slot) text.push_back(param(slot));
            sink.receive({st::Player{}, st::ConsumerRequest{st::Consumer::text, "SCREEN_TEXT", std::move(text)}});
            continue;
        }
        st::ObjectiveReward reward;
        if (type == "ADD_OBJECTIVE") { reward.action = st::ObjectiveAction::add; reward.objective.text_id = param(0); }
        else if (type == "REMOVE_OBJECTIVE") { reward.action = st::ObjectiveAction::remove; reward.identity = param(0); }
        else if (type == "OBJECTIVE_COMPLETE") { reward.action = st::ObjectiveAction::complete; reward.identity = param(0); }
        else if (type == "OBJECTIVE_FAILED") { reward.action = st::ObjectiveAction::fail; reward.identity = param(0); }
        else continue;
        if (!goals) goals.emplace(st::Player{});
        static_cast<void>(goals->apply(reward, sink));
    }
    std::vector<LiveStoryPresentationRequest> made;
    for (auto& event : sink.events) made.push_back({LiveStoryPresentationRequest::Kind::story, tick, false, std::move(event)});
    return made;
}

} // namespace eawr::platform::script_presentation
