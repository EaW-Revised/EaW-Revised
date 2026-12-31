#pragma once

#include "eawr/core/from_chars.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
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
    bool in_battle{}; // WST-124: its player was in a running battle after the tick that asked for it
};

// WST-48: an authored time or flag is read as the number the text starts with, and as zero when it starts with none
// (a script's "nil").
[[nodiscard]] inline double story_text_number(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    if (!text.empty() && text.front() == '+') text.remove_prefix(1);
    double value{};
    const auto read = core::from_chars(text.data(), text.data() + text.size(), value);
    return read.ec == std::errc{} && std::isfinite(value) ? value : 0.0;
}
// WST-48: the seconds a SCREEN_TEXT line stays: 5 when none are authored, -1 until it is removed. None for any other time at
// or below zero: such a line ends before it is ever drawn.
inline constexpr double story_text_default_seconds = 5.0;
[[nodiscard]] inline std::optional<double> story_text_seconds(const std::vector<std::string>& parameters) {
    const double seconds = parameters.size() < 2 || parameters[1].empty() ? story_text_default_seconds : story_text_number(parameters[1]);
    return seconds > 0.0 || seconds == -1.0 ? std::optional(seconds) : std::nullopt;
}
// Safety caps, not a rule of the original, which has none: a line goes when its time is over, or when it is replaced or removed.
// A display shows this many lines that stay until removed, and as many timed ones; each kind counts by itself, so a short line
// never costs a line that stays its place. Beyond that the oldest line that stays goes, or the timed one with the least time left.
inline constexpr std::size_t story_text_line_limit = 1024;

// WST-124: the places for tutorial arrows. An arrow that is not drawn holds its place too.
inline constexpr std::size_t story_arrow_limit = 10;
// The feed's own row, for one player: that player was in a running battle when it was published, so the galaxy's tutorial arrows
// asked for before it are gone, except the ones marked keep. Its place among the other rows tells which ones those are.
inline constexpr std::string_view story_battle_request = "BATTLE_RUNNING";
[[nodiscard]] inline bool is_story_battle(const sim::galactic::story::ConsumerRequest& request) {
    return request.consumer == sim::galactic::story::Consumer::control && request.reward_name == story_battle_request;
}

// A SCREEN_TEXT line that no later row took off: the request that put it there and how many wall seconds ago a reader could first
// see it. It is a record, not a visible line: a timed one may have run out, which only a display knows, because its life counts
// the time that display was drawn (GFC-39).
struct LiveStoryTextLine {
    LiveStoryPresentation row;
    double age{};
};
// The lines one display may be showing, which the feed keeps true for it: a row that replaces or removes a line, or
// Remove_All_Text, takes it out here too, whatever the display has read and whatever the feed's own record has forgotten. The
// display owns it and gives it to each read; only the feed looks inside, under its caller's lock. Local presentation only.
class LiveStoryTextWatch final {
private:
    friend class LiveStoryFeed;
    struct Line {
        std::uint64_t cursor{};
        std::string text_id;
    };
    std::vector<Line> lines_;
};

struct LiveStoryPresentations {
    std::uint64_t through{};
    bool incomplete{};
    // On overflow, the missed requests that set state (the latest of each: LiveStoryFeed::state_of, the command-bar movie, flash
    // stops) and summary requests precede the window in cursor order.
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
    // On overflow, the screen text lines that no row up to `through` took off, whoever owns their plot (WST-135), oldest first.
    // A reader takes the ones after its cursor from here, ends what ran out on its own clock and applies the cap. The list is
    // bounded, so a line that is missing here may still stand: `standing_text` tells that for the lines a display shows.
    std::vector<LiveStoryTextLine> text_lines;
    // On overflow, for a display with a watch: which of the lines it shows no row took off, by their row. It keeps exactly
    // those of its own lines; `text_lines` can have forgotten one of them.
    std::vector<std::uint64_t> standing_text;
    // On overflow, the missed requests that the tutorial arrows need (WST-124), in order, up to the window: the flashes, the hides
    // and the battles. They are for the arrows alone; their flash and camera move are over.
    std::vector<LiveStoryPresentation> lost_arrows;
    // On overflow: some of those were forgotten (LiveStoryFeed::arrow_retention). A reader then starts from no arrow at all, so
    // that none whose hide was forgotten stays up for good.
    bool arrows_cut{};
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
// newest `retention` events and the screen text lines those events leave up. For each owner that had an objective or goal event it also keeps a copy of that owner's goals state as
// of the latest batch, so a reader that fell behind can resynchronise without the events it lost.
class LiveStoryFeed final {
public:
    // Only says how long ago a screen text line came up; it ends none. A test passes its own times.
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t retention = 256;
    static constexpr std::size_t click_retention = 4096;
    static constexpr std::size_t arrow_retention = 1024; // requests for tutorial arrows, for each player
    // The timed screen text lines it remembers, run out or not. Beyond that it forgets the one whose time is over first on the
    // wall clock; a display that shows that line keeps it (LiveStoryTextWatch). Of the lines that stay until removed it
    // remembers the newest story_text_line_limit, which are the ones a display shows.
    static constexpr std::size_t timed_text_retention = story_text_line_limit;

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
    bool finish_movie(const std::uint64_t cursor, const Clock::time_point now = Clock::now()) {
        if (movies_.empty() || movies_.front().cursor != cursor) return false;
        movies_.pop_front();
        for (auto& line : text_) if (line.row.cursor > cursor) line.since = now; // nobody could see it behind the movie
        return true;
    }

    // Appends one tick's events (moved out). `goals(owner)` returns the owner's current goals state or null; it is asked
    // once per owner that had an objective or goal event in this batch, after the batch has been appended. `in_battle` are the
    // players who are in a running battle after this tick.
    template <class Goals>
    void publish(std::vector<sim::galactic::story::PresentationEvent>& events, Goals&& goals,
        const Clock::time_point now = Clock::now(), const std::set<sim::galactic::story::Player>& in_battle = {}) {
        for (const auto player : in_battle) {
            const bool shows = arrow_players_.contains(player) || std::any_of(events.begin(), events.end(), [&](const auto& event) {
                const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&event.payload);
                return event.owner == player && request && leaves_with_battle(*request); });
            if (shows) events.push_back({player, sim::galactic::story::ConsumerRequest{
                sim::galactic::story::Consumer::control, std::string(story_battle_request), {}}});
        }
        std::vector<sim::galactic::story::Player> changed;
        for (auto& event : events) {
            if ((std::holds_alternative<sim::galactic::story::ObjectiveChanged>(event.payload)
                || std::holds_alternative<sim::galactic::story::GoalChanged>(event.payload))
                && std::find(changed.begin(), changed.end(), event.owner) == changed.end()) changed.push_back(event.owner);
            const bool in_its_battle = in_battle.contains(event.owner);
            rows_.push_back({++cursor_, std::move(event), in_its_battle});
            // A quiet update cannot replace a pending open from the same plot.
            if (const auto* summary = std::get_if<sim::galactic::story::SummaryRequest>(&rows_.back().event.payload))
                summaries_[{rows_.back().event.owner, summary->action}] = rows_.back();
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&rows_.back().event.payload);
            if (play_movies_ && request && request->consumer == sim::galactic::story::Consumer::movie
                && request->reward_name == sim::galactic::story::full_movie_request && !request->parameters.empty())
                movies_.push_back({rows_.back().cursor, request->parameters.front(),
                    request->parameters.size() > 1 ? std::strtoull(request->parameters[1].c_str(), nullptr, 10) : 0,
                    request->parameters.size() < 3 || request->parameters[2] != "0"});
            if (request && request->consumer == sim::galactic::story::Consumer::text) keep_text(rows_.back(), *request, now);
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
            // WST-144: a lost stop would leave a flash running until the button is pressed.
            if (stops_flash(request)) {
                auto name = request->parameters.front();
                for (auto& ch : name) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                stops_[{rows_.back().event.owner, std::move(name)}] = rows_.back();
            }
            if (request) if (auto name = state_of(*request); !name.empty())
                states_[rows_.back().event.owner][std::move(name)] = rows_.back();
            // WST-48: a looping command-bar movie plays until another one or a stop. It is every seat's, whoever asked (WST-135).
            if (request && request->consumer == sim::galactic::story::Consumer::movie
                && request->reward_name != sim::galactic::story::full_movie_request) bar_movie_ = rows_.back();
            if (request && (shows_arrow(*request) || hides_arrow(*request) || is_story_battle(*request))) keep_arrows(rows_.back(), *request);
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
        const std::set<sim::galactic::story::Player>& human_owners = {}, const Clock::time_point now = Clock::now()) const {
        LiveStoryPresentations result;
        const auto last = movies_.empty() ? cursor_ : std::max(cursor, movies_.front().cursor);
        result.through = last;
        result.incomplete = !rows_.empty() && cursor < rows_.front().cursor - 1;
        if (result.incomplete && !movies_.empty()) return {cursor, false, {}, {}, {}, {}, {}, {}, {}, false};
        if (!owner) return result;
        if (result.incomplete) for (const auto& line : text_) result.text_lines.push_back({line.row, age(line, now)});
        const auto sees_dialog = [&](const auto player) { return player == *owner || !human_owners.contains(player); };
        if (result.incomplete) {
            // The state that left the window goes in front of it, so a reader applies it like any other row.
            if (const auto found = states_.find(*owner); found != states_.end())
                for (const auto& [name, row] : found->second) {
                    static_cast<void>(name);
                    if (row.cursor > cursor && row.cursor < rows_.front().cursor) result.events.push_back(row);
                }
            if (bar_movie_ && bar_movie_->cursor > cursor && bar_movie_->cursor < rows_.front().cursor)
                result.events.push_back(*bar_movie_);
            for (const auto& [key, row] : summaries_)
                if (sees_dialog(key.first) && row.cursor > cursor && row.cursor < rows_.front().cursor)
                    result.events.push_back(row);
            for (const auto& [key, row] : stops_)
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
                || std::holds_alternative<sim::galactic::story::SummaryRequest>(row.event.payload)
                || stops_flash(request); // it reaches every seat that the quiet mission's flash reaches
            if (row.event.owner == *owner || (dialog && sees_dialog(row.event.owner)) || (request && (request->consumer == sim::galactic::story::Consumer::text
                || request->consumer == sim::galactic::story::Consumer::movie))
                // WST-76: a story camera move or selection of a plot no human seat owns reaches the local screen too, and so
                // does its forced press (WST-75: the original presses the local bar whoever owns the plot, #11433).
                || (request && !human_owners.contains(row.event.owner) && (request->reward_name == "POSITION_CAMERA"
                    || request->reward_name == "SELECT_PLANET" || request->reward_name == "ZOOM_OUT" || request->reward_name == "ZOOM_IN"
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
            if (const auto found = arrows_.find(*owner); found != arrows_.end()) {
                result.arrows_cut = cursor < found->second.forgotten;
                for (const auto& row : found->second.rows)
                    if (row.cursor > cursor && row.cursor < rows_.front().cursor) result.lost_arrows.push_back(row);
            }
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

    // The same for a display that shows screen text. `shown` are the rows of the lines it has up as of `cursor`. The watch then
    // holds those that still stand and the ones this read gives it: all it can have up at its next read. That is at most the
    // display's lines (twice story_text_line_limit) and one read, so it is bounded. Both lists are in cursor order.
    [[nodiscard]] LiveStoryPresentations read(const std::shared_ptr<LiveStoryTextWatch>& watch, const std::vector<std::uint64_t>& shown,
        const std::uint64_t cursor, const std::optional<sim::galactic::story::Player> owner,
        const std::set<sim::galactic::story::Player>& human_owners = {}, const Clock::time_point now = Clock::now()) {
        auto result = after(cursor, owner, human_owners, now);
        if (!watch) return result;
        auto& lines = watch->lines_;
        std::erase_if(watches_, [](const auto& row) { return row.expired(); });
        if (std::none_of(watches_.begin(), watches_.end(), [&](const auto& row) { return row.lock() == watch; })) {
            lines.clear(); // it is new here, or comes from another game's feed
            watches_.push_back(watch);
        }
        std::erase_if(lines, [&](const auto& line) { return !std::binary_search(shown.begin(), shown.end(), line.cursor); });
        if (result.incomplete) for (const auto& line : lines) result.standing_text.push_back(line.cursor);
        if (!owner) return result; // it gets no text
        if (result.incomplete) {
            for (const auto& line : text_) if (line.row.cursor > cursor)
                lines.push_back({line.row.cursor, std::get<sim::galactic::story::ConsumerRequest>(line.row.event.payload).parameters.front()});
            return result;
        }
        for (const auto& row : rows_) {
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&row.event.payload);
            if (row.cursor <= cursor || !request || request->consumer != sim::galactic::story::Consumer::text) continue;
            take_off(lines, *request);
            // A row behind an unfinished movie is not given yet, but what it takes off counts already.
            if (row.cursor <= result.through && puts_up(*request)) lines.push_back({row.cursor, request->parameters.front()});
        }
        return result;
    }

private:
    // WST-124. Whether a FLASH_GUI gives an arrow only the HUD knows: it does on a button.
    [[nodiscard]] static bool shows_arrow(const sim::galactic::story::ConsumerRequest& request) {
        return request.consumer == sim::galactic::story::Consumer::gui && (request.reward_name == "FLASH_GUI"
            || request.reward_name == "FLASH_PLANET_GUI" || request.reward_name == "FLASH_PRODUCTION_CHOICE");
    }
    [[nodiscard]] static bool hides_arrow(const sim::galactic::story::ConsumerRequest& request) {
        return request.consumer == sim::galactic::story::Consumer::gui && request.reward_name == "HIDE_TUTORIAL_CURSOR";
    }
    [[nodiscard]] static bool leaves_with_battle(const sim::galactic::story::ConsumerRequest& request) {
        return shows_arrow(request) && (request.reward_name != "FLASH_PLANET_GUI" || request.parameters.size() < 5 || request.parameters[4].empty());
    }
    // A new arrow takes the first free place and a hide the first place with its label, so the order and the number of the requests
    // count, and a reader can have read any part of them. Only what changes no place for any reader is left out:
    // - what a battle drops at once: the flashes without keep right before it (the places they took are free again before any other
    //   request could need one), and an earlier battle with nothing in between;
    // - the same request once more after story_arrow_limit of it, with only flashes, or only hides, since: either it never gives an
    //   arrow, or every place is taken (whatever mode the arrows are from), or no arrow with that label is left.
    void keep_arrows(const LiveStoryPresentation& row, const sim::galactic::story::ConsumerRequest& request) {
        const auto of = [](const LiveStoryPresentation& kept) -> const auto& {
            return std::get<sim::galactic::story::ConsumerRequest>(kept.event.payload); };
        auto& [rows, forgotten] = arrows_[row.event.owner];
        if (is_story_battle(request)) {
            arrow_players_.erase(row.event.owner);
            while (!rows.empty() && (leaves_with_battle(of(rows.back())) || is_story_battle(of(rows.back())))) rows.pop_back();
        } else {
            const bool shows = shows_arrow(request);
            if (leaves_with_battle(request)) arrow_players_.insert(row.event.owner);
            std::size_t same{};
            for (auto kept = rows.rbegin(); kept != rows.rend() && (shows ? shows_arrow(of(*kept)) : hides_arrow(of(*kept))); ++kept)
                if (of(*kept).reward_name == request.reward_name && of(*kept).parameters == request.parameters
                    && ++same == story_arrow_limit) return;
        }
        rows.push_back(row);
        if (rows.size() > arrow_retention) {
            forgotten = rows.front().cursor;
            rows.pop_front();
        }
    }
    // What a request sets that lasts until a later request of the same name (empty: nothing). Only the latest one counts, and a
    // reader that lost it would keep the old state for good.
    [[nodiscard]] static std::string state_of(const sim::galactic::story::ConsumerRequest& request) {
        using sim::galactic::story::Consumer;
        const auto& name = request.reward_name;
        if (request.consumer == Consumer::control) {
            if (name == "STOP_ALL_MUSIC" || name == "RESUME_MODE_BASED_MUSIC") return "MUSIC"; // OPC-22/23
            // WST-75, WST-142, WST-147
            if (!request.parameters.empty() && (name == "LOCK_CONTROLS" || name == "SCROLL_LOCK" || name == "ENABLE_FLEET_COMBINE"
                || name == "LOCK_PLANET_SELECTION")) return name;
            // WGUI-104: each mode's advisor hints have a switch of their own.
            if (name == sim::galactic::story::advisor_hints_request && request.parameters.size() == 2) return name + '/' + request.parameters.front();
        }
        if (request.consumer == Consumer::camera && !request.parameters.empty()
            && (name == "LETTER_BOX_IN" || name == "LETTER_BOX_OUT")) return "LETTER_BOX";
        // WST-145: each slot keyword names one forced planet of its own.
        if (request.consumer == Consumer::gui && name == "SHOW_SPECIAL_SLOT" && request.parameters.size() == 3)
            return name + '/' + request.parameters[1];
        return {};
    }
    // WST-48, WGP-129, OPC-17: which lines a text request ends, by their id, and whether it puts one up itself.
    static void take_off(std::vector<LiveStoryTextWatch::Line>& lines, const sim::galactic::story::ConsumerRequest& request) {
        if (request.reward_name == "Remove_All_Text") lines.clear();
        else if (request.reward_name == "SCREEN_TEXT" && !request.parameters.empty())
            std::erase_if(lines, [&](const auto& line) { return line.text_id == request.parameters.front(); });
    }
    [[nodiscard]] static bool puts_up(const sim::galactic::story::ConsumerRequest& request) {
        const auto& parameters = request.parameters;
        return request.reward_name == "SCREEN_TEXT" && !parameters.empty() && !parameters.front().empty()
            && (parameters.size() <= 3 || parameters[3].empty()) && story_text_seconds(parameters);
    }
    [[nodiscard]] static bool stops_flash(const sim::galactic::story::ConsumerRequest* request) {
        return request && request->consumer == sim::galactic::story::Consumer::gui
            && request->reward_name == "GUI_Component_Stop_Flash" && request->parameters.size() == 1;
    }

    struct TextLine {
        LiveStoryPresentation row;
        double seconds{}; // -1: until removed
        Clock::time_point since; // when a reader could first see it
    };
    [[nodiscard]] double age(const TextLine& line, const Clock::time_point now) const {
        if (!movies_.empty() && line.row.cursor > movies_.front().cursor) return 0.0; // still hidden behind the movie
        return std::max(0.0, std::chrono::duration<double>(now - line.since).count());
    }
    // WST-48, WGP-129: the lines that the rows leave up. The same id replaces its line and goes to the end.
    void keep_text(const LiveStoryPresentation& row, const sim::galactic::story::ConsumerRequest& request, const Clock::time_point now) {
        for (const auto& row_of : watches_) if (const auto watch = row_of.lock()) take_off(watch->lines_, request);
        if (request.reward_name == "Remove_All_Text") { text_.clear(); return; }
        const auto& parameters = request.parameters;
        if (request.reward_name != "SCREEN_TEXT" || parameters.empty() || parameters.front().empty()) return;
        std::erase_if(text_, [&](const TextLine& line) {
            return std::get<sim::galactic::story::ConsumerRequest>(line.row.event.payload).parameters.front() == parameters.front(); });
        if (!puts_up(request)) return;
        const auto seconds = story_text_seconds(parameters);
        const auto timed = static_cast<std::size_t>(std::count_if(text_.begin(), text_.end(), [](const TextLine& line) { return line.seconds > 0.0; }));
        if (*seconds > 0.0) {
            const auto end = [](const TextLine& line) { // a line that stays never ends
                return line.seconds > 0.0 ? std::chrono::duration<double>(line.since.time_since_epoch()).count() + line.seconds
                                          : std::numeric_limits<double>::infinity(); };
            if (timed >= timed_text_retention) text_.erase(std::min_element(text_.begin(), text_.end(),
                [&](const TextLine& a, const TextLine& b) { return end(a) < end(b); }));
        } else if (text_.size() - timed >= story_text_line_limit) {
            // The rows alone tell which lines that stay are up, so this one is off every display, also when a later row makes room.
            const auto oldest = std::find_if(text_.begin(), text_.end(), [](const TextLine& line) { return line.seconds < 0.0; });
            for (const auto& row_of : watches_) if (const auto watch = row_of.lock())
                std::erase_if(watch->lines_, [&](const auto& line) { return line.cursor == oldest->row.cursor; });
            text_.erase(oldest);
        }
        text_.push_back({row, *seconds, now});
    }

    bool play_movies_{};
    std::deque<LiveStoryMovie> movies_;
    std::uint64_t cursor_{};
    std::deque<LiveStoryPresentation> rows_;
    std::deque<LiveStoryPresentation> clicks_;
    std::vector<TextLine> text_;
    std::vector<std::weak_ptr<LiveStoryTextWatch>> watches_; // one for each display that reads
    std::map<std::pair<sim::galactic::story::Player, sim::galactic::story::SummaryAction>, LiveStoryPresentation> summaries_;
    std::map<std::pair<sim::galactic::story::Player, std::string>, LiveStoryPresentation> stops_; // the latest by owner and component
    std::map<sim::galactic::story::Player, sim::galactic::story::GoalsState> objectives_;
    std::map<sim::galactic::story::Player,
        std::map<std::pair<std::string, std::string>, LiveStoryPresentation>> gui_;
    std::map<sim::galactic::story::Player, std::map<std::string, LiveStoryPresentation>> gui_last_disable_;
    std::map<sim::galactic::story::Player, std::map<std::string, LiveStoryPresentation>> states_; // the latest by owner and state_of
    std::optional<LiveStoryPresentation> bar_movie_;
    struct Arrows {
        std::deque<LiveStoryPresentation> rows;
        std::uint64_t forgotten{}; // the last row that arrow_retention pushed out
    };
    std::map<sim::galactic::story::Player, Arrows> arrows_;
    std::set<sim::galactic::story::Player> arrow_players_; // with a flash that the next battle drops
    std::map<sim::galactic::story::Player,
        std::map<std::tuple<std::string, std::string, std::string>, LiveStoryPresentation>> gates_;
};

} // namespace eawr::platform
