#pragma once

#include "eawr/sim/galactic/story_goals.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace eawr::viewer::galactic {

// What the story scripts asked of this screen's build tray through EawrTray (docs/ui/tray-lua-api.md). Local
// presentation state of one seat: never saved, hashed or replayed, and nothing reads it back into the game.
class TrayScriptState final {
public:
    // Applies one Consumer::tray request. False when it is for another seat or changes nothing.
    bool apply(const sim::galactic::story::ConsumerRequest& request, const std::uint32_t seat) {
        namespace story = sim::galactic::story;
        if (request.consumer != story::Consumer::tray || request.parameters.empty()) return false;
        const auto& wanted = request.parameters.front();
        if (wanted != "0" && wanted != std::to_string(seat)) return false;
        if (request.reward_name == story::tray_hide_request) {
            std::set<std::string> next;
            for (std::size_t at = 1; at < request.parameters.size(); ++at) next.insert(upper(request.parameters[at]));
            if (next == hidden_) return false;
            hidden_ = std::move(next);
        } else if (request.reward_name == story::tray_selected_request && request.parameters.size() == 3) {
            const bool lit = request.parameters[2] == "1";
            const auto [at, added] = selected_.try_emplace(upper(request.parameters[1]), lit);
            if (!added && at->second == lit) return false;
            at->second = lit;
        } else {
            return false;
        }
        ++revision_;
        return true;
    }

    // Upper-case type names the tray and the build bar leave out.
    [[nodiscard]] const std::set<std::string>& hidden() const noexcept { return hidden_; }
    // Upper-case control name to lit, for every control a script has set.
    [[nodiscard]] const std::map<std::string, bool>& selected() const noexcept { return selected_; }
    // Changes with every visible change, so a paused screen redraws.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }

    void clear() {
        if (hidden_.empty() && selected_.empty()) return;
        hidden_.clear();
        selected_.clear();
        ++revision_;
    }

    [[nodiscard]] static std::string upper(std::string_view text) {
        std::string out(text);
        for (auto& c : out)
            if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        return out;
    }

private:
    std::set<std::string> hidden_;
    std::map<std::string, bool> selected_;
    std::uint64_t revision_{};
};

} // namespace eawr::viewer::galactic
