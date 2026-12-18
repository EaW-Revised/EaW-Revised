#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::viewer::galactic {

// WST-136: which command-bar components a click may act on. DISABLE_EVENT and ENABLE_EVENT change it (kind, component);
// only the GUI click kind and "all" are read here. Component names compare exactly, as in the original.
class StoryClickGate final {
public:
    void apply(const bool enable, const std::string_view kind, const std::string_view component) {
        if (is(kind, "TUTORIAL_ALL")) {
            all_enabled_ = enable;
            enabled_.clear();
            disabled_.clear();
            return;
        }
        if (!is(kind, "TUTORIAL_CLICK_GUI")) return;
        const std::string name{component};
        if (!enable) {
            if (std::find(disabled_.begin(), disabled_.end(), name) == disabled_.end()) disabled_.push_back(name);
        } else if (all_enabled_) {
            std::erase(disabled_, name);
        } else {
            enabled_.push_back(name);
        }
    }
    [[nodiscard]] bool allows(const std::string_view component) const {
        const auto matches = [&](const std::string& entry) { return entry.empty() || entry == component; };
        if (all_enabled_) return std::none_of(disabled_.begin(), disabled_.end(), matches);
        // The options and story buttons stay usable when everything else is off.
        if (component == "b_option_g" || component == "b_option_t" || component == "b_story_arc_g" || component == "b_story_arc_t") return true;
        return std::any_of(enabled_.begin(), enabled_.end(), matches);
    }

private:
    [[nodiscard]] static bool is(const std::string_view text, const std::string_view upper) {
        return std::equal(text.begin(), text.end(), upper.begin(), upper.end(),
            [](const char a, const char b) { return (a >= 'a' && a <= 'z' ? static_cast<char>(a - 32) : a) == b; });
    }
    bool all_enabled_{true};
    std::vector<std::string> disabled_, enabled_;
};

} // namespace eawr::viewer::galactic
