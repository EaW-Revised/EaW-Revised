#pragma once

#include "eawr/core/from_chars.hpp"

#include "eawr/platform/live_story_feed.hpp"
#include "eawr/sim/galactic/story_goals.hpp"
#include "notice_text.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eawr::viewer::galactic {

// WST-48 position 3: the text variable of a SCREEN_TEXT line is "an object type whose name fills" it. The name shown is the
// type's Text_ID text when the text database has that key, else the authored Text_ID key itself (the stock rule for a key with
// no entry: it shows as itself), else the type name when the type has no Text_ID or is not in the catalog. Halo's morale
// header names a stand-in type per number ("50") whose Text_ID is that number. Evidence: WST-48 (position 3, "an object type
// whose name fills the text variable"), WGP-128 (optionally resolves an object type for display-name substitution) and WGP-129,
// debug build (the overlay adapter localizes and optionally formats the supplied type's display name). WGP-129 leaves the
// format step itself open; the printf-style fill is the project's existing notice filler.
template <class TextIdOf, class Text>
[[nodiscard]] std::string story_text_variable_text(std::string_view type_name, const TextIdOf& text_id_of, const Text& text) {
    constexpr std::string_view blank = " \t\r\n";
    const std::optional<std::string> id = text_id_of(type_name);
    if (!id) return std::string(type_name);
    const auto first = id->find_first_not_of(blank);
    if (first == std::string::npos) return std::string(type_name);
    const auto key = id->substr(first, id->find_last_not_of(blank) - first + 1);
    const std::string shown = text(key);
    return shown.empty() ? key : shown;
}

// A %s / %ls in the resolved line takes the variable; a line without one, or without a variable, stays as resolved.
[[nodiscard]] inline std::string story_text_fill(const std::string& resolved, const std::string& variable) {
    if (variable.empty()) return resolved;
    return expand_printf_notice(resolved, std::span<const std::string>(&variable, 1));
}

// What a SCREEN_TEXT line shows, in the galaxy and in a story battle alike: its text id resolved, with %s filled by the name of
// its variable's object type (story_text_variable_text); a line without a variable shows the resolved text unchanged.
template <class Resolve, class TextIdOf, class Text>
[[nodiscard]] std::string story_text_shown(const std::string& text_id, std::string_view variable, const Resolve& resolve,
    const TextIdOf& text_id_of, const Text& text) {
    std::string resolved = resolve(text_id);
    if (variable.empty()) return resolved;
    return story_text_fill(resolved, story_text_variable_text(variable, text_id_of, text));
}


// The text a story plot puts on the HUD (#236 PR B; WST-47, WST-48): the objective list and the SCREEN_TEXT lines. The
// class only mirrors the presentation events the session published for this seat; it never reaches the simulation, and
// nothing here is saved or hashed (the objective list itself is story state the session saves, and it republishes the
// list after a load). It knows no text id or component name: the widget resolves ids through the text database.
class StoryTextState final {
public:
    // WST-48: the seconds default is 5; -1 (stock) keeps the line until a later SCREEN_TEXT removes it.
    static constexpr double default_seconds = platform::story_text_default_seconds;
    static constexpr std::size_t max_lines = platform::story_text_line_limit; // up at a time, for each kind

    enum class Style { plain, hint, system, task };
    struct Line {
        std::string text_id;
        std::string variable; // parameter 3 as authored: the object type whose name fills the text's %s (empty: none)
        double seconds_left{}; // negative: until removed
        bool teletype{true};
        std::optional<std::array<float, 3>> colour; // three authored numbers; the widget maps them to a colour
        Style style{Style::plain};
        std::uint64_t identity{}; // transient display generation; repeated keys restart reveal
        std::uint64_t cursor{}; // the feed row that put it up; 0 without a feed
        double shown_seconds{}; // wall seconds it was up before this reader got it: its letters begin that far on (GFC-40)
    };

    // One presentation event of this seat. Returns whether it was one of this class's (objectives or screen text).
    // `cursor` is the event's place in the feed, for a later resync.
    bool apply(const sim::galactic::story::PresentationEvent& event, const std::uint64_t cursor = 0) {
        namespace st = sim::galactic::story;
        if (const auto* changed = std::get_if<st::ObjectiveChanged>(&event.payload)) { objective(*changed); return true; }
        const auto* request = std::get_if<st::ConsumerRequest>(&event.payload);
        if (!request || request->consumer != st::Consumer::text) return false;
        // OPC-17: a battle script's Remove_All_Text takes every screen text line off, the timed ones and the ones kept until
        // removed; the objective list stays.
        if (request->reward_name == "Remove_All_Text") { lines_.clear(); return true; }
        if (request->reward_name != "SCREEN_TEXT") return false;
        screen_text(request->parameters, cursor);
        return true;
    }

    // One read of the feed after `cursor`, and the lines' life moved on by `elapsed`, the seconds the display was drawn since its
    // last read (GFC-39). A reader that fell behind takes the published state; the rows it still got are part of that state.
    void read(const platform::LiveStoryPresentations& published, std::uint64_t& cursor, const double elapsed) {
        if (published.incomplete) {
            advance(elapsed); // the lines it has; the published ones bring their own age
            resync(published.objectives.value_or(sim::galactic::story::GoalsState{}));
            resync_lines(published, cursor, elapsed);
        } else {
            for (const auto& row : published.events) static_cast<void>(apply(row.event, row.cursor));
            advance(elapsed);
        }
        cursor = std::max(cursor, published.through); // it includes filtered rows for the other owners
    }

    // Counts the timed lines down; a line that reaches zero leaves. A negative line stays until a removal.
    void advance(double seconds) {
        for (auto& line : lines_) {
            if (line.seconds_left <= 0.0) continue;
            line.seconds_left = std::max(0.0, line.seconds_left - std::max(0.0, seconds));
        }
        std::erase_if(lines_, [](const Line& line) { return line.seconds_left == 0.0; });
    }

    // A reader that fell behind the feed rebuilds the objective list from the session's state instead of from the events it
    // missed.
    void resync(const sim::galactic::story::GoalsState& state) {
        objectives_ = state.objectives;
        visible_ = state.objectives_visible;
    }
    // And the screen text. A line it shows goes on as it is, with its own life and reveal, unless a lost row took it off. The
    // published lines up to `known`, the last row it has read, are the ones it had: one that it no longer shows ran out or was put
    // out by the caps here, and does not come back. A newer one is charged the whole time drawn since the last read, as a line that
    // comes in an ordinary read is (GFC-39); its letters go by its age. The caps then count what is up.
    void resync_lines(const platform::LiveStoryPresentations& published, const std::uint64_t known, const double elapsed) {
        const auto& standing = published.standing_text;
        std::erase_if(lines_, [&](const Line& line) { return !std::binary_search(standing.begin(), standing.end(), line.cursor); });
        for (const auto& [row, age] : published.text_lines) {
            const auto* request = std::get_if<sim::galactic::story::ConsumerRequest>(&row.event.payload);
            if (row.cursor <= known || !request) continue;
            auto line = read_line(request->parameters, row.cursor);
            if (!line) continue;
            if (line->seconds_left > 0.0 && (line->seconds_left -= std::max(0.0, elapsed)) <= 0.0) continue; // it ran out
            line->shown_seconds = age;
            line->identity = ++identity_;
            put_up(std::move(*line));
        }
    }

    [[nodiscard]] const std::vector<sim::galactic::story::Objective>& objectives() const noexcept { return objectives_; }
    [[nodiscard]] bool objectives_visible() const noexcept { return visible_; }
    [[nodiscard]] const std::vector<Line>& lines() const noexcept { return lines_; }
    // The feed rows of the lines that are up, for its next read (LiveStoryFeed::read).
    [[nodiscard]] std::vector<std::uint64_t> shown() const {
        std::vector<std::uint64_t> rows;
        for (const auto& line : lines_) rows.push_back(line.cursor);
        return rows;
    }

    [[nodiscard]] static std::optional<double> number(std::string_view text) {
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
        if (text.empty()) return std::nullopt;
        if (text.front() == '+') text.remove_prefix(1);
        double value{};
        const auto [stop, error] = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || stop != text.data() + text.size()) return std::nullopt;
        return value;
    }
    // Three space-separated numbers (an authored colour), or nothing.
    [[nodiscard]] static std::optional<std::array<float, 3>> colour(std::string_view text) {
        std::array<float, 3> out{};
        for (auto& channel : out) {
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
            const auto end = text.find_first_of(" \t");
            const auto value = number(text.substr(0, end));
            if (!value) return std::nullopt;
            channel = static_cast<float>(*value);
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end);
        }
        return out;
    }

private:
    void objective(const sim::galactic::story::ObjectiveChanged& changed) {
        namespace st = sim::galactic::story;
        visible_ = changed.visible;
        const auto first = [&](std::string_view identity) {
            return std::find_if(objectives_.begin(), objectives_.end(), [&](const auto& row) { return row.text_id == identity; });
        };
        switch (changed.action) {
        case st::ObjectiveAction::add:
            if (changed.value) {
                const auto size = static_cast<std::int64_t>(objectives_.size());
                const auto at = changed.index >= 0 && changed.index <= size ? changed.index : size;
                objectives_.insert(objectives_.begin() + at, *changed.value);
            }
            break;
        case st::ObjectiveAction::replace:
        case st::ObjectiveAction::complete:
        case st::ObjectiveAction::fail:
            if (const auto at = first(changed.identity); at != objectives_.end() && changed.value) *at = *changed.value;
            break;
        case st::ObjectiveAction::remove:
            if (const auto at = first(changed.identity); at != objectives_.end()) objectives_.erase(at);
            break;
        case st::ObjectiveAction::remove_all: objectives_.clear(); break;
        case st::ObjectiveAction::display: break;
        }
    }

    void screen_text(const std::vector<std::string>& parameters, const std::uint64_t cursor) {
        if (parameters.empty() || parameters.front().empty()) return;
        // WGP-129: exact-key replacement or removal; case-distinct keys remain independent.
        std::erase_if(lines_, [&](const Line& existing) { return existing.text_id == parameters.front(); });
        auto line = read_line(parameters, cursor);
        if (!line) return;
        line->identity = ++identity_;
        put_up(std::move(*line));
    }

    // The new line is the last one. Only a line of its own kind ever makes room for it, and only at the safety cap: the oldest that
    // stays until removed, or the timed one with the least time left. LiveStoryFeed::keep_text chooses in the same way.
    void put_up(Line line) {
        const bool stays = line.seconds_left < 0.0;
        const auto same_kind = [&](const Line& other) { return (other.seconds_left < 0.0) == stays; };
        if (static_cast<std::size_t>(std::count_if(lines_.begin(), lines_.end(), same_kind)) >= max_lines)
            lines_.erase(stays ? std::find_if(lines_.begin(), lines_.end(), same_kind)
                : std::min_element(lines_.begin(), lines_.end(), [&](const Line& a, const Line& b) {
                    return same_kind(a) && (!same_kind(b) || a.seconds_left < b.seconds_left); }));
        lines_.push_back(std::move(line));
    }

    // WST-48 positions: 1 text id, 2 seconds (default 5, -1 until removed), 3 object type (kept as `variable`; the widget
    // fills the text's %s with its name, see story_text_variable_text), 4 any text removes the line, 5 teletype (default on, 0 off), 6 colour as three
    // space-separated numbers, 7 a style word (Hint, System, Task; case-insensitive). None for the removal form, and for a time
    // that ends the line before it is ever drawn: only -1 keeps a line until removed.
    [[nodiscard]] static std::optional<Line> read_line(const std::vector<std::string>& parameters, const std::uint64_t cursor) {
        const auto at = [&](std::size_t slot) -> std::string_view { return slot < parameters.size() ? std::string_view(parameters[slot]) : std::string_view{}; };
        const auto seconds = platform::story_text_seconds(parameters);
        if (at(0).empty() || !at(3).empty() || !seconds) return std::nullopt;
        Line line;
        line.text_id = std::string(at(0));
        line.variable = std::string(at(2));
        line.seconds_left = *seconds;
        if (!at(4).empty()) line.teletype = static_cast<int>(platform::story_text_number(at(4))) != 0;
        line.colour = colour(at(5));
        line.style = style(at(6));
        line.cursor = cursor;
        return line;
    }

    [[nodiscard]] static Style style(std::string_view word) {
        std::string lower(word);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "hint") return Style::hint;
        if (lower == "system") return Style::system;
        if (lower == "task") return Style::task;
        return Style::plain;
    }

    std::vector<sim::galactic::story::Objective> objectives_;
    bool visible_{true};
    std::vector<Line> lines_;
    std::uint64_t identity_{};
};

} // namespace eawr::viewer::galactic
