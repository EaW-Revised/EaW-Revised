#pragma once

#include "eawr/core/from_chars.hpp"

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
    static constexpr double default_seconds = 5.0;
    // A safety cap, not a rule of the original: a mod's selected-planet panel keeps one line per fact and structure.
    static constexpr std::size_t max_lines = 128;

    enum class Style { plain, hint, system, task };
    struct Line {
        std::string text_id;
        std::string variable; // parameter 3 as authored: the object type whose name fills the text's %s (empty: none)
        double seconds_left{}; // negative: until removed
        bool teletype{true};
        std::optional<std::array<float, 3>> colour; // three authored numbers; the widget maps them to a colour
        Style style{Style::plain};
        std::uint64_t identity{}; // transient display generation; repeated keys restart reveal
    };

    // One presentation event of this seat. Returns whether it was one of this class's (objectives or screen text).
    bool apply(const sim::galactic::story::PresentationEvent& event) {
        namespace st = sim::galactic::story;
        if (const auto* changed = std::get_if<st::ObjectiveChanged>(&event.payload)) { objective(*changed); return true; }
        const auto* request = std::get_if<st::ConsumerRequest>(&event.payload);
        if (!request || request->consumer != st::Consumer::text) return false;
        // OPC-17: a battle script's Remove_All_Text takes every screen text line off, the timed ones and the ones kept until
        // removed; the objective list stays.
        if (request->reward_name == "Remove_All_Text") { lines_.clear(); return true; }
        if (request->reward_name != "SCREEN_TEXT") return false;
        screen_text(request->parameters);
        return true;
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
    // missed. The timed lines are local and transient; the ones that were lost stay lost.
    void resync(const sim::galactic::story::GoalsState& state) {
        objectives_ = state.objectives;
        visible_ = state.objectives_visible;
    }

    [[nodiscard]] const std::vector<sim::galactic::story::Objective>& objectives() const noexcept { return objectives_; }
    [[nodiscard]] bool objectives_visible() const noexcept { return visible_; }
    [[nodiscard]] const std::vector<Line>& lines() const noexcept { return lines_; }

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

    // WST-48 positions: 1 text id, 2 seconds (default 5, -1 until removed), 3 object type (kept as `variable`; the widget
    // fills the text's %s with its name, see story_text_variable_text), 4 any text removes the line, 5 teletype (default on, 0 off), 6 colour as three
    // space-separated numbers, 7 a style word (Hint, System, Task; case-insensitive).
    void screen_text(const std::vector<std::string>& parameters) {
        const auto at = [&](std::size_t slot) -> std::string_view { return slot < parameters.size() ? std::string_view(parameters[slot]) : std::string_view{}; };
        const auto id = at(0);
        if (id.empty()) return;
        if (!at(3).empty()) { // remove the line instead of showing it
            const auto found = std::find_if(lines_.begin(), lines_.end(), [&](const Line& line) { return line.text_id == id; });
            if (found != lines_.end()) lines_.erase(found);
            return;
        }
        Line line;
        line.text_id = std::string(id);
        line.variable = std::string(at(2));
        line.seconds_left = at(1).empty() ? default_seconds : leading_number(at(1));
        if (!at(4).empty()) line.teletype = static_cast<int>(leading_number(at(4))) != 0;
        line.colour = colour(at(5));
        line.style = style(at(6));
        // WGP-129: exact-key replacement; case-distinct keys remain independent.
        std::erase_if(lines_, [&](const Line& existing) { return existing.text_id == id; });
        // WST-48: only -1 keeps a line until removed. Any other time at or below zero ends it before it is ever drawn.
        if (line.seconds_left <= 0.0 && line.seconds_left != -1.0) return;
        line.identity = ++identity_;
        if (lines_.size() >= max_lines) lines_.erase(lines_.begin());
        lines_.push_back(std::move(line));
    }

    // WST-48: an authored time or flag is read as the number the text starts with, and as zero when it starts with none
    // (a script's "nil").
    [[nodiscard]] static double leading_number(std::string_view text) {
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
        if (!text.empty() && text.front() == '+') text.remove_prefix(1);
        double value{};
        const auto read = eawr::core::from_chars(text.data(), text.data() + text.size(), value);
        return read.ec == std::errc{} && std::isfinite(value) ? value : 0.0;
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
