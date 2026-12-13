#pragma once

#include "eawr/sim/galactic/story_goals.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::platform {

// WST-58: a holocron goal's presentation request for the plot owner's seat, in trigger order. Local rendering input
// only (never saved, hashed or replayed); a reader that falls behind the bounded window sees `incomplete`.
struct LiveStoryPresentation {
    std::uint64_t cursor{};
    sim::galactic::story::PresentationEvent event;
};
struct LiveStoryPresentations {
    std::uint64_t through{};
    bool incomplete{};
    std::vector<LiveStoryPresentation> events;
    // Set only with `incomplete` (legacy #236): the owner's goals and objectives as they stood at `through`. A reader that
    // mirrors the objective or holocron-goal list rebuilds it from this instead of from the events it missed, and ignores `events`.
    std::optional<sim::galactic::story::GoalsState> objectives;
    // On overflow, the latest state-setting GUI call for each component and
    // property. This is a local presentation projection, not checkpoint state.
    std::vector<LiveStoryPresentation> gui_state;
};

// The bounded feed of story presentation events (one writer, many readers; the caller holds its own lock). It keeps the
// newest `retention` events. For each owner that had an objective or goal event it also keeps a copy of that owner's goals state as
// of the latest batch, so a reader that fell behind can resynchronise without the events it lost.
class LiveStoryFeed final {
public:
    static constexpr std::size_t retention = 256;

    // Appends one tick's events (moved out). `goals(owner)` returns the owner's current goals state or null; it is asked
    // once per owner that had an objective or goal event in this batch, after the batch has been appended.
    template <class Goals>
    void publish(std::vector<sim::galactic::story::PresentationEvent>& events, Goals&& goals) {
        std::vector<sim::galactic::story::Player> changed;
        for (auto& event : events) {
            if ((std::holds_alternative<sim::galactic::story::ObjectiveChanged>(event.payload)
                || std::holds_alternative<sim::galactic::story::GoalChanged>(event.payload))
                && std::find(changed.begin(), changed.end(), event.owner) == changed.end()) changed.push_back(event.owner);
            rows_.push_back({++cursor_, std::move(event)});
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&rows_.back().event.payload);
            if (request && request->consumer == sim::galactic::story::Consumer::gui && request->parameters.size() >= 2
                && (request->reward_name == "GUI_Component_Visibility" || request->reward_name == "GUI_Component_Enable"
                    || request->reward_name == "GUI_Component_Text" || request->reward_name == "GUI_Button_Icon")) {
                auto name = request->parameters.front();
                for (auto& ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                if (request->reward_name == "GUI_Component_Enable" && request->parameters[1] == "0")
                    gui_last_disable_[rows_.back().event.owner][name] = rows_.back();
                gui_[rows_.back().event.owner][{std::move(name), request->reward_name}] = rows_.back();
            }
            // docs/ui/tray-lua-api.md: the latest hidden list per seat and the latest lit state per seat and control are
            // state too, so a reader that fell behind gets them with the GUI state.
            if (request && request->consumer == sim::galactic::story::Consumer::tray && !request->parameters.empty()) {
                const bool selected = request->reward_name == sim::galactic::story::tray_selected_request;
                auto key = request->parameters.front();
                if (selected && request->parameters.size() >= 2) key += "/" + request->parameters[1];
                gui_[rows_.back().event.owner][{std::move(key), request->reward_name}] = rows_.back();
            }
            if (rows_.size() > retention) rows_.pop_front(); // a presentation bound, not a gameplay limit
        }
        events.clear();
        for (const auto owner : changed) if (const auto* state = goals(owner)) objectives_[owner] = *state;
    }

    [[nodiscard]] std::uint64_t through() const noexcept { return cursor_; }

    // The events after `cursor` for one owner (none for an unknown owner), or, when the reader's cursor has fallen off the
    // front of the window, `incomplete` with the owner's objective state.
    [[nodiscard]] LiveStoryPresentations after(std::uint64_t cursor, std::optional<sim::galactic::story::Player> owner) const {
        LiveStoryPresentations result;
        result.through = cursor_;
        result.incomplete = !rows_.empty() && cursor < rows_.front().cursor - 1;
        if (!owner) return result;
        for (const auto& row : rows_)
            if (row.cursor > cursor && row.event.owner == *owner) result.events.push_back(row);
        if (result.incomplete) {
            const auto at = objectives_.find(*owner);
            result.objectives = at == objectives_.end() ? sim::galactic::story::GoalsState{} : at->second;
            if (const auto found = gui_.find(*owner); found != gui_.end()) {
                for (const auto& [key, event] : found->second) { static_cast<void>(key); result.gui_state.push_back(event); }
            }
            // A shell disable also hides it; a later enable does not undo that
            // side effect. Keep the last disable even when a later enable is
            // the latest value of that property, then replay both in order.
            if (const auto found = gui_last_disable_.find(*owner); found != gui_last_disable_.end()) {
                const auto latest_owner = gui_.find(*owner);
                for (const auto& [name, event] : found->second) {
                    if (latest_owner == gui_.end()) { result.gui_state.push_back(event); continue; }
                    const auto latest = latest_owner->second.find({name, "GUI_Component_Enable"});
                    if (latest == latest_owner->second.end() || latest->second.cursor != event.cursor)
                        result.gui_state.push_back(event);
                }
            }
            std::sort(result.gui_state.begin(), result.gui_state.end(), [](const auto& a, const auto& b) { return a.cursor < b.cursor; });
        }
        return result;
    }

private:
    std::uint64_t cursor_{};
    std::deque<LiveStoryPresentation> rows_;
    std::map<sim::galactic::story::Player, sim::galactic::story::GoalsState> objectives_;
    std::map<sim::galactic::story::Player,
        std::map<std::pair<std::string, std::string>, LiveStoryPresentation>> gui_;
    std::map<sim::galactic::story::Player, std::map<std::string, LiveStoryPresentation>> gui_last_disable_;
};

} // namespace eawr::platform
