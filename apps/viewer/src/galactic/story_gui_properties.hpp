#pragma once

#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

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

    template<class Apply> void for_each(Apply&& apply) const {
        for (const auto& [key, request] : latest_) { static_cast<void>(key); apply(request); }
    }

private:
    std::map<std::pair<std::string, std::string>, Request> latest_;
};

} // namespace eawr::viewer::galactic
