#pragma once

#include "eawr/sim/galactic/story_goals.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace eawr::platform {

// WST-58: one presentation request with the player whose plot raised it, in trigger order. Local rendering input
// only (never saved, hashed or replayed); a reader that falls behind the bounded window sees `incomplete`.
struct LiveStoryPresentation {
    std::uint64_t cursor{};
    sim::galactic::story::PresentationEvent event;
};
struct LiveStoryPresentations {
    std::uint64_t through{};
    bool incomplete{};
    // On overflow, missed locks, letterbox changes and summary requests precede the window in cursor order.
    std::vector<LiveStoryPresentation> events;
    // On overflow, the owner's objectives and all goals visible to this seat at `through`. Rebuild lists from
    // this snapshot instead of replaying changes, then apply summary requests from `events`.
    std::optional<sim::galactic::story::GoalsState> objectives;
    // On overflow, the latest state-setting GUI call for each component and
    // property. This is a local presentation projection, not checkpoint state.
    std::vector<LiveStoryPresentation> gui_state;
    // On overflow, the input requests after the reader's cursor, in order: every FORCE_CLICK_GUI, and the latest
    // DISABLE_EVENT and ENABLE_EVENT per input kind and component (WST-136). A press is not state, so it cannot be
    // coalesced, and a script's first burst can be far longer than the window.
    std::vector<LiveStoryPresentation> forced_clicks;
};

// WST-73: a full-screen movie the story asked for that the host has not finished yet. `cursor` is its request's place in the feed,
// `movie` its number for StoryMovieDone, `holds` whether the galaxy stands still while it plays.
struct LiveStoryMovie {
    std::uint64_t cursor{};
    std::string name;
    std::uint64_t movie{};
    bool holds{true};
    friend bool operator==(const LiveStoryMovie&, const LiveStoryMovie&) = default;
};

// The bounded feed of story presentation events (one writer, many readers; the caller holds its own lock). It keeps the
// newest `retention` events. For each owner that had an objective or goal event it also keeps a copy of that owner's goals state as
// of the latest batch, so a reader that fell behind can resynchronise without the events it lost.
class LiveStoryFeed final {
public:
    static constexpr std::size_t retention = 256;
    static constexpr std::size_t click_retention = 4096;

    // WST-73: with a host that plays full-screen movies, each START_MOVIE request waits in movie() until finish_movie(), and
    // no reader sees what the story asked for after it: the movie covers the whole window. The movies are kept
    // apart from the bounded window, so a long burst behind one cannot lose it. Off, a movie request is an ordinary row.
    void play_movies(const bool on) noexcept { play_movies_ = on; }
    [[nodiscard]] std::optional<LiveStoryMovie> movie() const {
        return movies_.empty() ? std::nullopt : std::optional<LiveStoryMovie>(movies_.front());
    }
    // Whether an unfinished movie holds the galaxy. One that plays over a running galaxy (it follows another movie's end) does not.
    [[nodiscard]] bool movie_holds() const {
        return std::any_of(movies_.begin(), movies_.end(), [](const auto& row) { return row.holds; });
    }
    [[nodiscard]] bool plays(const std::uint64_t movie) const {
        return std::any_of(movies_.begin(), movies_.end(), [&](const auto& row) { return row.movie == movie; });
    }
    // The front movie ended, was skipped or cannot be played. False for any other cursor.
    bool finish_movie(const std::uint64_t cursor) {
        if (movies_.empty() || movies_.front().cursor != cursor) return false;
        movies_.pop_front();
        return true;
    }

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
            // A quiet update cannot replace a pending open from the same plot.
            if (const auto* summary = std::get_if<sim::galactic::story::SummaryRequest>(&rows_.back().event.payload))
                summaries_[{rows_.back().event.owner, summary->action}] = rows_.back();
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&rows_.back().event.payload);
            if (play_movies_ && request && request->consumer == sim::galactic::story::Consumer::movie
                && request->reward_name == sim::galactic::story::full_movie_request && !request->parameters.empty())
                movies_.push_back({rows_.back().cursor, request->parameters.front(),
                    request->parameters.size() > 1 ? std::strtoull(request->parameters[1].c_str(), nullptr, 10) : 0,
                    request->parameters.size() < 3 || request->parameters[2] != "0"});
            if (request && request->consumer == sim::galactic::story::Consumer::gui && request->parameters.size() >= 2
                && (request->reward_name == "GUI_Component_Visibility" || request->reward_name == "GUI_Component_Enable"
                    || request->reward_name == "GUI_Component_Text" || request->reward_name == "GUI_Button_Icon")) {
                auto name = request->parameters.front();
                for (auto& ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                if (request->reward_name == "GUI_Component_Enable" && request->parameters[1] == "0")
                    gui_last_disable_[rows_.back().event.owner][name] = rows_.back();
                gui_[rows_.back().event.owner][{std::move(name), request->reward_name}] = rows_.back();
            }
            if (request && request->consumer == sim::galactic::story::Consumer::gui && request->reward_name == "FORCE_CLICK_GUI") {
                clicks_.push_back(rows_.back());
                if (clicks_.size() > click_retention) clicks_.pop_front();
            }
            // WST-75: a lock or a letterbox is state too. A lost release would leave the HUD locked or hidden for good.
            if (request && !request->parameters.empty()) {
                const auto& name = request->reward_name;
                const bool lock = request->consumer == sim::galactic::story::Consumer::control
                    && (name == "LOCK_CONTROLS" || name == "SCROLL_LOCK");
                const bool letterbox = request->consumer == sim::galactic::story::Consumer::camera
                    && (name == "LETTER_BOX_IN" || name == "LETTER_BOX_OUT");
                if (lock || letterbox) locks_[rows_.back().event.owner][lock ? name : "LETTER_BOX"] = rows_.back();
            }
            // WST-136: what a click may act on is state. A lost disable would leave a locked choice clickable.
            if (request && request->consumer == sim::galactic::story::Consumer::gui && request->parameters.size() == 2
                && (request->reward_name == "DISABLE_EVENT" || request->reward_name == "ENABLE_EVENT")) {
                auto kind = request->parameters[0];
                for (auto& ch : kind) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
                auto& gates = gates_[rows_.back().event.owner];
                const bool all = kind == "TUTORIAL_ALL";
                if (all) gates.clear(); // it forgets every earlier switch
                gates[{request->reward_name, std::move(kind), all ? std::string() : request->parameters[1]}] = rows_.back();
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

    // The events after `cursor` for one owner and every screen text and movie request (none for an unknown owner), or, when the reader's cursor has fallen off the
    // front of the window, `incomplete` with the owner's objective state. An unfinished full-screen movie ends the view at its
    // own request; a reader that has also fallen behind gets nothing until the movie is done, and resynchronises then.
    [[nodiscard]] LiveStoryPresentations after(std::uint64_t cursor, std::optional<sim::galactic::story::Player> owner,
        const std::set<sim::galactic::story::Player>& human_owners = {}) const {
        LiveStoryPresentations result;
        const auto last = movies_.empty() ? cursor_ : std::max(cursor, movies_.front().cursor);
        result.through = last;
        result.incomplete = !rows_.empty() && cursor < rows_.front().cursor - 1;
        if (result.incomplete && !movies_.empty()) return {cursor, false, {}, {}, {}, {}};
        if (!owner) return result;
        const auto sees_dialog = [&](const auto player) { return player == *owner || !human_owners.contains(player); };
        if (result.incomplete) {
            // The locks that left the window go in front of it, so a reader applies them like any other row.
            if (const auto found = locks_.find(*owner); found != locks_.end())
                for (const auto& [name, row] : found->second) {
                    static_cast<void>(name);
                    if (row.cursor > cursor && row.cursor < rows_.front().cursor) result.events.push_back(row);
                }
            for (const auto& [key, row] : summaries_)
                if (sees_dialog(key.first) && row.cursor > cursor && row.cursor < rows_.front().cursor)
                    result.events.push_back(row);
            std::sort(result.events.begin(), result.events.end(), [](const auto& a, const auto& b) { return a.cursor < b.cursor; });
        }
        for (const auto& row : rows_) {
            if (row.cursor > last) break;
            if (row.cursor <= cursor) continue;
            // WST-135: screen text and the command-bar movie go to the local HUD whichever player's plot asked for them.
            // WST-58: so do the holocron goals and the summary request of a story dialog, but only for a plot whose owner has
            // no human seat (a campaign's intro plot belongs to a non-playable player; the original opens its summary for the
            // local player all the same). One human's plot never opens on another human's HUD.
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&row.event.payload);
            const bool dialog = std::holds_alternative<sim::galactic::story::GoalChanged>(row.event.payload)
                || std::holds_alternative<sim::galactic::story::SummaryRequest>(row.event.payload);
            if (row.event.owner == *owner || (dialog && sees_dialog(row.event.owner)) || (request && (request->consumer == sim::galactic::story::Consumer::text
                || request->consumer == sim::galactic::story::Consumer::movie))
                // WST-76: a story camera move or selection of a plot no human seat owns reaches the local screen too, and so
                // does its forced press (WST-75: the original presses the local bar whoever owns the plot, #11433).
                || (request && !human_owners.contains(row.event.owner) && (request->reward_name == "POSITION_CAMERA"
                    || request->reward_name == "SELECT_PLANET" || request->reward_name == "ZOOM_OUT"
                    || request->reward_name == "FORCE_CLICK_GUI")))
                result.events.push_back(row);
        }
        if (result.incomplete) {
            const auto at = objectives_.find(*owner);
            result.objectives = at == objectives_.end() ? sim::galactic::story::GoalsState{} : at->second;
            // Only holocron goals are shared. Keep objectives and their visibility local.
            auto& goals = result.objectives->goals;
            for (const auto& [player, state] : objectives_)
                if (player != *owner && sees_dialog(player))
                    goals.insert(goals.end(), state.goals.begin(), state.goals.end());
            for (const auto& row : clicks_)
                if (row.cursor > cursor && (row.event.owner == *owner || !human_owners.contains(row.event.owner)))
                    result.forced_clicks.push_back(row);
            if (const auto found = gates_.find(*owner); found != gates_.end()) {
                for (const auto& [key, event] : found->second) {
                    static_cast<void>(key);
                    if (event.cursor > cursor) result.forced_clicks.push_back(event);
                }
                std::sort(result.forced_clicks.begin(), result.forced_clicks.end(),
                    [](const auto& a, const auto& b) { return a.cursor < b.cursor; });
            }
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
    bool play_movies_{};
    std::deque<LiveStoryMovie> movies_;
    std::uint64_t cursor_{};
    std::deque<LiveStoryPresentation> rows_;
    std::deque<LiveStoryPresentation> clicks_;
    std::map<std::pair<sim::galactic::story::Player, sim::galactic::story::SummaryAction>, LiveStoryPresentation> summaries_;
    std::map<sim::galactic::story::Player, sim::galactic::story::GoalsState> objectives_;
    std::map<sim::galactic::story::Player,
        std::map<std::pair<std::string, std::string>, LiveStoryPresentation>> gui_;
    std::map<sim::galactic::story::Player, std::map<std::string, LiveStoryPresentation>> gui_last_disable_;
    std::map<sim::galactic::story::Player, std::map<std::string, LiveStoryPresentation>> locks_;
    std::map<sim::galactic::story::Player,
        std::map<std::tuple<std::string, std::string, std::string>, LiveStoryPresentation>> gates_;
};

} // namespace eawr::platform
