#pragma once

#include "eawr/core/text.hpp"
#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// A shell's enable and visibility are separate. Retail hides on disable but
// enabling alone does not show it; a visibility request can show it later.
[[nodiscard]] inline std::optional<bool> story_shell_visibility_effect(
    const sim::galactic::story::ConsumerRequest& request) {
    if (request.consumer != sim::galactic::story::Consumer::gui || request.parameters.size() < 2) return std::nullopt;
    if (request.reward_name == "GUI_Component_Visibility") return request.parameters[1] == "1";
    if (request.reward_name == "GUI_Component_Enable" && request.parameters[1] == "0") return false;
    return std::nullopt;
}

// A selector shell authors overlay components (enabled_/disabled_ ...) on the real button's bone, with the same rectangle at
// other depths (or the same one). Retail's pointer ray returns one component: the shell is drawn in ascending depth, so the
// one nearest the viewer (the highest z) answers, and meshes at equal depth tie to the first in bone order. Every other
// candidate with that rectangle is shadowed. Candidates arrive in bone order.
struct StoryPickCandidate final {
    std::string name;
    data::ui::ReferenceRect rect;
    float z_min{}, z_max{};
};

[[nodiscard]] inline std::set<std::string> story_pick_shadowed(const std::vector<StoryPickCandidate>& candidates) {
    std::set<std::string> shadowed;
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& candidate = candidates[index];
        for (std::size_t other = 0; other < candidates.size(); ++other) {
            if (other == index || !(candidates[other].rect == candidate.rect)) continue;
            const bool nearer = candidates[other].z_max > candidate.z_max;
            const bool tied_earlier = candidates[other].z_max == candidate.z_max && other < index;
            if (nearer || tied_earlier) {
                shadowed.insert(candidate.name);
                break;
            }
        }
    }
    return shadowed;
}

// Latest state-setting calls, including those received before a dialog shell
// is constructed. Local presentation state only; actions are not replayed.
// SGC-19: a save keeps them in the viewer's hints, because a loaded script does not repeat its calls.
class StoryGuiProperties final {
public:
    using Request = sim::galactic::story::ConsumerRequest;

    void record(const Request& request) {
        if (request.consumer != sim::galactic::story::Consumer::gui || request.parameters.size() < 2) return;
        if (request.reward_name != "GUI_Component_Visibility" && request.reward_name != "GUI_Component_Enable"
            && request.reward_name != "GUI_Component_Text" && request.reward_name != "GUI_Button_Icon") return;
        auto name = request.parameters.front();
        for (auto& ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        latest_[{std::move(name), request.reward_name}] = request;
    }

    // Visibility and Enable calls act on one state of a shell, in call order, so only their joint effect is kept: shown, hidden,
    // or (an Enable(true) alone) built with its authored state.
    void record_shell(const Request& request) {
        if (request.consumer != sim::galactic::story::Consumer::gui || request.parameters.size() < 2) return;
        if (request.reward_name != "GUI_Component_Visibility" && request.reward_name != "GUI_Component_Enable") return;
        const auto visible = story_shell_visibility_effect(request);
        const auto known = std::find_if(shells_.begin(), shells_.end(), [&](const auto& row) {
            return core::iequals(row.first, request.parameters.front()); });
        if (known == shells_.end()) shells_.emplace_back(request.parameters.front(), visible);
        else if (visible) known->second = visible;
    }

    // The calls that bring a new screen to this state: shells first, so their controls exist when their own calls come.
    [[nodiscard]] std::vector<Request> requests() const {
        std::vector<Request> result;
        for (const auto& [name, visible] : shells_)
            result.push_back({sim::galactic::story::Consumer::gui, visible ? "GUI_Component_Visibility" : "GUI_Component_Enable",
                {name, !visible || *visible ? "1" : "0"}});
        for_each([&](const Request& request) { result.push_back(request); });
        return result;
    }

    template<class Apply> void for_each(Apply&& apply) const {
        for (const auto& [key, request] : latest_) { static_cast<void>(key); apply(request); }
    }

private:
    std::map<std::pair<std::string, std::string>, Request> latest_;
    std::vector<std::pair<std::string, std::optional<bool>>> shells_; // in the order the script first named them
};

// SGC-19: the script-set state of the dialog shells, as the viewer's save hints carry it.
struct StoryGuiState final {
    std::vector<StoryGuiProperties::Request> requests;
    std::vector<std::string> selected; // the shells' Tab and Toggle buttons that are selected
    friend bool operator==(const StoryGuiState& a, const StoryGuiState& b) {
        return a.selected == b.selected && std::equal(a.requests.begin(), a.requests.end(), b.requests.begin(), b.requests.end(),
            [](const auto& x, const auto& y) {
                return x.consumer == y.consumer && x.reward_name == y.reward_name && x.parameters == y.parameters; });
    }
};

inline void encode_story_gui(std::vector<std::uint8_t>& bytes, const StoryGuiState& state) {
    const auto number = [&](const std::size_t value) {
        for (unsigned b = 0; b < 4; ++b) bytes.push_back(static_cast<std::uint8_t>(value >> (8U * b)));
    };
    const auto text = [&](const std::string& value) { number(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); };
    number(state.requests.size());
    for (const auto& request : state.requests) {
        text(request.reward_name); number(request.parameters.size());
        for (const auto& parameter : request.parameters) text(parameter);
    }
    number(state.selected.size());
    for (const auto& name : state.selected) text(name);
}

// Reads what encode_story_gui wrote from `at` to the end of the bytes; anything else is no state at all.
[[nodiscard]] inline std::optional<StoryGuiState> decode_story_gui(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    bool valid = at <= bytes.size();
    const auto number = [&]() -> std::size_t {
        if (!valid || bytes.size() - at < 4) { valid = false; return 0; }
        std::uint32_t value{};
        for (unsigned b = 0; b < 4; ++b) value |= static_cast<std::uint32_t>(bytes[at++]) << (8U * b);
        return value;
    };
    const auto text = [&]() -> std::string {
        const auto size = number();
        if (!valid || size > bytes.size() - at) { valid = false; return {}; }
        const auto first = bytes.begin() + static_cast<std::ptrdiff_t>(at);
        at += size;
        return {first, first + static_cast<std::ptrdiff_t>(size)};
    };
    StoryGuiState state;
    for (auto left = number(); valid && left; --left) {
        StoryGuiProperties::Request request{sim::galactic::story::Consumer::gui, text(), {}};
        for (auto parameters = number(); valid && parameters; --parameters) request.parameters.push_back(text());
        state.requests.push_back(std::move(request));
    }
    for (auto left = number(); valid && left; --left) state.selected.push_back(text());
    if (!valid || at != bytes.size()) return std::nullopt;
    return state;
}

} // namespace eawr::viewer::galactic
